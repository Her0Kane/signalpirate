using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32;
using NAudio.CoreAudioApi;
using NAudio.CoreAudioApi.Interfaces;

namespace SignalPirate.Services;

/// <summary>
/// Diagnostic monitor and live mitigation service ("Spotify + Discord Guard").
///
/// Runs all Core Audio COM enumeration and session monitoring on a dedicated
/// MTA background thread so the WPF UI never blocks or hits STA COM contention.
/// Always records real Core Audio events to guard.log (next to the executable)
/// and surfaces verified state transitions to the UI.
/// When IsGuardEnabled is false, this service is strictly read-only and changes nothing.
/// </summary>
public sealed class SpotifyDiscordGuardService : IMMNotificationClient, IDisposable
{
    private const string DuckingRegistrySubKey = @"Software\Microsoft\Multimedia\Audio";
    private const string DuckingRegistryValueName = "UserDuckingPreference";
    private const int DuckingDoNothing = 3;

    private const byte VkMediaPlayPause = 0xB3;
    private const uint KeyEventfKeyUp = 0x0002;
    private const uint WmAppCommand = 0x0319;
    private const int AppCommandMediaPlay = 46;

    private static readonly TimeSpan DiscordEventWindow = TimeSpan.FromSeconds(5.0);

    private readonly object _sync = new();
    private readonly string _logFilePath;
    private readonly ManualResetEventSlim _stopEvent = new(false);
    private readonly Thread _workerThread;
    private readonly ConcurrentDictionary<string, string> _deviceNameCache = new(StringComparer.OrdinalIgnoreCase);

    // Owned by _workerThread (MTA) so COM pointers stay in one apartment and stay rooted against GC.
    private MMDeviceEnumerator? _enumerator;
    private readonly Dictionary<string, WatchedSession> _watchedSessions = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, WatchedDeviceManager> _watchedManagers = new(StringComparer.OrdinalIgnoreCase);

    private volatile bool _disposed;
    private bool _isGuardEnabled;
    private bool _isAutoResumeEnabled;

    // Saved UserDuckingPreference for strict restore when Guard turns off or app exits.
    private bool _duckingSaved;
    private bool _duckingExistedBefore;
    private int _savedDuckingValue;

    // Tracked live state
    private HashSet<int> _knownDiscordPids = new();
    private AudioSessionState? _lastSpotifyState;
    private uint _lastSpotifyPid;
    private string? _lastSpotifyRenderDeviceId;
    private string? _lastSpotifyRenderDeviceName;

    private bool _discordCaptureActive;
    private string? _discordCaptureDeviceName;
    private DateTime? _discordContinuousVoiceStartUtc;
    private DateTime? _discordQuietSinceUtc;

    // Proactive 500ms Discord capture gain micro-dip state (resets Discord's 30s Spotify kill-timer)
    private bool _dipActive;
    private DateTime _dipEndUtc;
    private float _savedDiscordCapVol = 1.0f;
    private WatchedSession? _dippedSession;
    private int _proactiveGateCount;

    // Discrete Discord event tracking (for 5s correlation window & single-shot auto-resume)
    private long _currentDiscordEventId;
    private long _lastAutoResumedEventId;
    private DateTime _lastDiscordEventUtc = DateTime.MinValue;
    private string _lastDiscordEventDescription = string.Empty;
    private int _autoResumeInFlight;

    public event Action<string>? StatusChanged;
    public event Action<string?>? HintChanged;
    public event Action? TopologyChanged;

    public string LogFilePath => _logFilePath;
    public string CurrentStatus { get; private set; } = "Guard idle (diagnostic logging active).";
    public string? CurrentHint { get; private set; }

    public SpotifyDiscordGuardService()
    {
        _logFilePath = Path.Combine(AppContext.BaseDirectory, "guard.log");
        LogLine("=== SpotifyDiscordGuardService starting ===");

        _workerThread = new Thread(WorkerLoop)
        {
            Name = "SpotifyDiscordGuard-MTA",
            IsBackground = true
        };
        _workerThread.SetApartmentState(ApartmentState.MTA);
        _workerThread.Start();
    }

    public bool IsGuardEnabled
    {
        get { lock (_sync) return _isGuardEnabled; }
        set
        {
            lock (_sync)
            {
                if (_isGuardEnabled == value) return;
                _isGuardEnabled = value;
            }

            if (value)
            {
                ApplyDuckingGuardOn();
                UpdateStatus($"Guard ON at {NowShort()} — preventing Discord 30s voice-transmit Spotify auto-pause.");
            }
            else
            {
                ForceRestoreCaptureDip();
                RestoreDuckingGuardOff();
                SetHint(null);
                UpdateStatus($"Guard OFF at {NowShort()} — previous Windows ducking setting restored; passive logging only.");
            }
        }
    }

    public bool IsAutoResumeEnabled
    {
        get { lock (_sync) return _isAutoResumeEnabled; }
        set
        {
            lock (_sync)
            {
                if (_isAutoResumeEnabled == value) return;
                _isAutoResumeEnabled = value;
            }
            LogLine($"Auto-resume opt-in set to {(value ? "ON" : "OFF")}.");
        }
    }

    // -------------------------------------------------------------------------
    // Dedicated MTA Worker Loop
    // -------------------------------------------------------------------------

    private void WorkerLoop()
    {
        try
        {
            _enumerator = new MMDeviceEnumerator();
            LogBaselineSnapshot(_enumerator);
            _enumerator.RegisterEndpointNotificationCallback(this);

            AttachNewDeviceManagers(_enumerator);
            PollSessions(_enumerator);

            while (!_stopEvent.Wait(150))
            {
                if (_disposed) break;
                PollTick(_enumerator);
            }
        }
        catch (Exception ex)
        {
            LogLine($"WorkerLoop fatal error: {ex.Message}");
        }
        finally
        {
            CleanupComResources();
        }
    }

    private void CleanupComResources()
    {
        ForceRestoreCaptureDip();

        if (_enumerator != null)
        {
            try { _enumerator.UnregisterEndpointNotificationCallback(this); } catch { }
        }

        lock (_sync)
        {
            foreach (var ws in _watchedSessions.Values) ws.Dispose();
            _watchedSessions.Clear();

            foreach (var wm in _watchedManagers.Values) wm.Dispose();
            _watchedManagers.Clear();
        }

        try { _enumerator?.Dispose(); } catch { }
        _enumerator = null;
    }

    private string GetCachedDeviceName(MMDeviceEnumerator? enumerator, string? deviceId)
    {
        if (string.IsNullOrWhiteSpace(deviceId)) return "(none)";
        if (_deviceNameCache.TryGetValue(deviceId, out var cached)) return cached;
        if (enumerator == null) return deviceId;

        var resolved = AudioDeviceService.SafeDeviceName(enumerator, deviceId);
        if (!string.Equals(resolved, deviceId, StringComparison.Ordinal))
        {
            _deviceNameCache[deviceId] = resolved;
        }
        return resolved;
    }

    private void LogBaselineSnapshot(MMDeviceEnumerator enumerator)
    {
        try
        {
            LogLine($"OS: {Environment.OSVersion} | BaseDir: {AppContext.BaseDirectory}");
            var duck = ReadUserDuckingPreference(out bool exists);
            LogLine($"Registry HKCU\\{DuckingRegistrySubKey}\\{DuckingRegistryValueName}: {(exists ? duck.ToString() : "<not set>")}");

            foreach (var flow in new[] { DataFlow.Render, DataFlow.Capture })
            {
                foreach (var dev in enumerator.EnumerateAudioEndPoints(flow, DeviceState.Active))
                {
                    using (dev)
                    {
                        _deviceNameCache[dev.ID] = dev.FriendlyName;
                        LogLine($"Baseline Active Endpoint [{flow}]: {dev.FriendlyName} ({dev.ID})");
                    }
                }

                foreach (var role in new[] { Role.Console, Role.Multimedia, Role.Communications })
                {
                    var defId = AudioDeviceService.SafeDefaultId(enumerator, flow, role);
                    var defName = GetCachedDeviceName(enumerator, defId);
                    LogLine($"Baseline Default [{flow}/{role}]: {defName} ({defId ?? "none"})");
                }
            }

            _knownDiscordPids = GetProcessIdsByName("Discord");
            LogLine(_knownDiscordPids.Count > 0
                ? $"Baseline Discord processes already running: PIDs [{string.Join(", ", _knownDiscordPids)}]"
                : "Baseline Discord processes: none running.");
        }
        catch (Exception ex)
        {
            LogLine($"Baseline snapshot error: {ex.Message}");
        }
    }

    private void PollTick(MMDeviceEnumerator enumerator)
    {
        try
        {
            var currentDiscordPids = GetProcessIdsByName("Discord");
            bool discordJustLaunched = false;
            lock (_sync)
            {
                if (_knownDiscordPids.Count == 0 && currentDiscordPids.Count > 0)
                {
                    discordJustLaunched = true;
                }
                _knownDiscordPids = currentDiscordPids;
            }

            if (discordJustLaunched)
            {
                RecordDiscordTrigger($"Discord launched (PIDs: {string.Join(",", currentDiscordPids)})");
            }

            AttachNewDeviceManagers(enumerator);
            PollSessions(enumerator);
        }
        catch (Exception ex)
        {
            LogLine($"PollTick exception: {ex.Message}");
        }
    }

    private void AttachNewDeviceManagers(MMDeviceEnumerator enumerator)
    {
        foreach (var flow in new[] { DataFlow.Render, DataFlow.Capture })
        {
            MMDeviceCollection? endpoints;
            try
            {
                endpoints = enumerator.EnumerateAudioEndPoints(flow, DeviceState.Active);
            }
            catch
            {
                continue;
            }

            foreach (var device in endpoints)
            {
                string devId = device.ID;
                bool alreadyWatched;
                lock (_sync)
                {
                    alreadyWatched = _watchedManagers.ContainsKey(devId);
                }

                if (alreadyWatched)
                {
                    device.Dispose();
                    continue;
                }

                try
                {
                    string devName = device.FriendlyName;
                    _deviceNameCache[devId] = devName;
                    var mgr = device.AudioSessionManager;
                    var mgrEntry = new WatchedDeviceManager(device, mgr, flow, devId, devName, OnSessionCreatedCallback);
                    lock (_sync)
                    {
                        _watchedManagers[devId] = mgrEntry;
                    }
                }
                catch
                {
                    device.Dispose();
                }
            }
        }
    }

    private void PollSessions(MMDeviceEnumerator enumerator)
    {
        List<WatchedDeviceManager> managers;
        lock (_sync)
        {
            managers = _watchedManagers.Values.ToList();
        }

        foreach (var mgrEntry in managers)
        {
            try
            {
                mgrEntry.Manager.RefreshSessions();
                var sessions = mgrEntry.Manager.Sessions;
                if (sessions == null) continue;

                for (int i = 0; i < sessions.Count; i++)
                {
                    TryWatchSession(sessions[i], mgrEntry.Flow, mgrEntry.DeviceId, mgrEntry.DeviceName);
                }
            }
            catch
            {
                // Endpoint may have disconnected mid-poll.
            }
        }

        InspectLiveSessions();
    }

    private void OnSessionCreatedCallback(WatchedDeviceManager mgrEntry, IAudioSessionControl newSessionCom)
    {
        if (_disposed) return;
        try
        {
            var ctrl = new AudioSessionControl(newSessionCom);
            TryWatchSession(ctrl, mgrEntry.Flow, mgrEntry.DeviceId, mgrEntry.DeviceName, fromCreatedCallback: true);
            TopologyChanged?.Invoke();
        }
        catch (Exception ex)
        {
            LogLine($"OnSessionCreated error on {mgrEntry.DeviceName}: {ex.Message}");
        }
    }

    private void TryWatchSession(
        AudioSessionControl session,
        DataFlow flow,
        string deviceId,
        string deviceName,
        bool fromCreatedCallback = false)
    {
        if (session.IsSystemSoundsSession) return;
        uint pid = session.GetProcessID;
        if (pid == 0) return;

        var state = SafeState(session);
        if (state == AudioSessionState.AudioSessionStateExpired) return;

        string procName = AudioDeviceService.SafeProcessName(pid);
        bool isSpotify = IsSpotifyProcess(procName);
        bool isDiscord = IsDiscordProcess(procName);
        if (!isSpotify && !isDiscord) return;

        string instanceId;
        try
        {
            instanceId = $"{flow}|{deviceId}|{session.GetSessionInstanceIdentifier}";
        }
        catch
        {
            return;
        }

        lock (_sync)
        {
            if (_watchedSessions.ContainsKey(instanceId)) return;
            var watcher = new WatchedSession(this, session, pid, procName, isSpotify, isDiscord, flow, deviceId, deviceName);
            _watchedSessions[instanceId] = watcher;
        }

        LogLine($"Session appeared {(fromCreatedCallback ? "(CreatedEvent)" : "(Discovered)")}: " +
                $"App={procName} PID={pid} Flow={flow} State={state} Device=\"{deviceName}\" ({deviceId})");

        if (isDiscord)
        {
            if (flow == DataFlow.Capture)
            {
                RecordDiscordTrigger($"Discord capture session opened on \"{deviceName}\" (State={state})");
                CheckBluetoothOrSeparateMicHint(deviceName);
            }
            else
            {
                RecordDiscordTrigger($"Discord render session opened on \"{deviceName}\" (State={state})");
            }
        }
    }

    private void InspectLiveSessions()
    {
        bool spotifyAnyActive = false;
        bool spotifyAnyPresent = false;
        uint spotifyPid = 0;
        string? spotifyDevId = null;
        string? spotifyDevName = null;

        bool discordCapActive = false;
        bool discordCapMuted = false;
        float discordCapVol = 1.0f;
        string? discordCapDevName = null;
        float discordCapPeak = 0f;
        WatchedSession? activeDiscordCapSession = null;

        // Complete active 500ms capture gain micro-dip if elapsed
        bool dipCompleted = false;
        lock (_sync)
        {
            if (_dipActive && DateTime.UtcNow >= _dipEndUtc)
            {
                try
                {
                    if (_dippedSession != null)
                    {
                        _dippedSession.Session.SimpleAudioVolume.Volume = _savedDiscordCapVol;
                    }
                }
                catch { }
                _dipActive = false;
                _dippedSession = null;
                _discordContinuousVoiceStartUtc = null;
                _discordQuietSinceUtc = null;
                dipCompleted = true;
            }
        }
        if (dipCompleted)
        {
            LogLine($"Proactive Voice-Gate #{_proactiveGateCount} completed: restored Discord capture volume to {_savedDiscordCapVol:F3}.");
        }

        lock (_sync)
        {
            var expiredKeys = new List<string>();
            foreach (var kvp in _watchedSessions)
            {
                var ws = kvp.Value;
                var st = SafeState(ws.Session);
                if (st == AudioSessionState.AudioSessionStateExpired)
                {
                    expiredKeys.Add(kvp.Key);
                    continue;
                }

                if (ws.IsSpotify && ws.Flow == DataFlow.Render)
                {
                    spotifyAnyPresent = true;
                    spotifyPid = ws.Pid;
                    if (st == AudioSessionState.AudioSessionStateActive)
                    {
                        spotifyAnyActive = true;
                        spotifyDevId = ws.DeviceId;
                        spotifyDevName = ws.DeviceName;
                    }
                    else if (spotifyDevId == null)
                    {
                        spotifyDevId = ws.DeviceId;
                        spotifyDevName = ws.DeviceName;
                    }
                }
                else if (ws.IsDiscord && ws.Flow == DataFlow.Capture)
                {
                    if (st == AudioSessionState.AudioSessionStateActive)
                    {
                        discordCapActive = true;
                        discordCapDevName = ws.DeviceName;
                        activeDiscordCapSession = ws;
                        try
                        {
                            discordCapMuted = ws.Session.SimpleAudioVolume.Mute;
                            discordCapVol = ws.Session.SimpleAudioVolume.Volume;
                            float p = ws.Session.AudioMeterInformation.MasterPeakValue;
                            if (p > discordCapPeak) discordCapPeak = p;
                        }
                        catch { }
                    }
                }
            }

            foreach (var k in expiredKeys)
            {
                if (_watchedSessions.Remove(k, out var dead))
                {
                    dead.Dispose();
                }
            }
        }

        bool captureJustStarted = false;
        double continuousVoiceSec = 0;
        bool triggerProactiveDip = false;
        double triggerStreakSec = 0;

        lock (_sync)
        {
            if (discordCapActive && !_discordCaptureActive)
            {
                captureJustStarted = true;
            }
            _discordCaptureActive = discordCapActive;
            _discordCaptureDeviceName = discordCapDevName;

            if (!_dipActive && spotifyAnyActive && discordCapActive && !discordCapMuted && discordCapVol > 0.02f)
            {
                if (discordCapPeak > 0.0005f)
                {
                    _discordQuietSinceUtc = null;
                    _discordContinuousVoiceStartUtc ??= DateTime.UtcNow;
                }
                else
                {
                    _discordQuietSinceUtc ??= DateTime.UtcNow;
                    if ((DateTime.UtcNow - _discordQuietSinceUtc.Value).TotalMilliseconds >= 750.0)
                    {
                        _discordContinuousVoiceStartUtc = null;
                    }
                }

                if (_discordContinuousVoiceStartUtc.HasValue)
                {
                    continuousVoiceSec = (DateTime.UtcNow - _discordContinuousVoiceStartUtc.Value).TotalSeconds;
                    bool softWindow = continuousVoiceSec >= 14.0 && discordCapPeak < 0.055f;
                    bool hardWindow = continuousVoiceSec >= 23.5;

                    if (_isGuardEnabled && activeDiscordCapSession != null && (softWindow || hardWindow))
                    {
                        _savedDiscordCapVol = discordCapVol;
                        _dippedSession = activeDiscordCapSession;
                        try
                        {
                            activeDiscordCapSession.Session.SimpleAudioVolume.Volume = 0.0f;
                            _dipActive = true;
                            _dipEndUtc = DateTime.UtcNow.AddMilliseconds(500);
                            _proactiveGateCount++;
                            triggerProactiveDip = true;
                            triggerStreakSec = continuousVoiceSec;
                        }
                        catch { }
                    }
                }
            }
            else if (!_dipActive)
            {
                _discordContinuousVoiceStartUtc = null;
                _discordQuietSinceUtc = null;
            }
        }

        if (triggerProactiveDip)
        {
            LogLine($"Proactive Voice-Gate #{_proactiveGateCount}: dipped Discord capture volume to 0 for 500ms at {triggerStreakSec:F1}s streak to prevent Discord 30s Spotify auto-pause.");
            UpdateStatus($"Guard active: reset Discord 30s voice-transmit timer at {triggerStreakSec:F1}s (gate #{_proactiveGateCount}) — Spotify uninterrupted.");
        }

        if (captureJustStarted && discordCapDevName != null)
        {
            RecordDiscordTrigger($"Discord mic capture became Active on \"{discordCapDevName}\"");
            CheckBluetoothOrSeparateMicHint(discordCapDevName);
        }

        if (spotifyAnyPresent)
        {
            var newAggregateState = spotifyAnyActive
                ? AudioSessionState.AudioSessionStateActive
                : AudioSessionState.AudioSessionStateInactive;

            AudioSessionState? prevState;
            lock (_sync)
            {
                prevState = _lastSpotifyState;
                _lastSpotifyState = newAggregateState;
                if (spotifyPid != 0) _lastSpotifyPid = spotifyPid;
                if (spotifyAnyActive && spotifyDevId != null)
                {
                    _lastSpotifyRenderDeviceId = spotifyDevId;
                    _lastSpotifyRenderDeviceName = spotifyDevName;
                }
            }

            if (prevState != newAggregateState)
            {
                LogLine($"Spotify aggregate state: {(prevState?.ToString() ?? "None")} -> {newAggregateState} " +
                        $"on \"{spotifyDevName ?? "unknown"}\" (DiscordCaptureActive={discordCapActive}, ContinuousMicSec={continuousVoiceSec:F1}s)");

                if (prevState == AudioSessionState.AudioSessionStateActive &&
                    newAggregateState == AudioSessionState.AudioSessionStateInactive)
                {
                    HandleSpotifyPaused(continuousVoiceSec, discordCapActive, discordCapDevName);
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Core Audio Session Event Callbacks
    // -------------------------------------------------------------------------

    private void OnWatchedSessionStateChanged(WatchedSession ws, AudioSessionState newState)
    {
        LogLine($"SessionStateChanged: App={ws.ProcessName} PID={ws.Pid} Flow={ws.Flow} " +
                $"NewState={newState} Device=\"{ws.DeviceName}\"");

        if (ws.IsDiscord && ws.Flow == DataFlow.Capture && newState == AudioSessionState.AudioSessionStateActive)
        {
            RecordDiscordTrigger($"Discord capture session Active on \"{ws.DeviceName}\"");
            CheckBluetoothOrSeparateMicHint(ws.DeviceName);
        }

        TopologyChanged?.Invoke();
    }

    private void OnWatchedSessionDisconnected(WatchedSession ws, AudioSessionDisconnectReason reason)
    {
        LogLine($"SessionDisconnected: App={ws.ProcessName} PID={ws.Pid} Flow={ws.Flow} " +
                $"Reason={reason} Device=\"{ws.DeviceName}\" ({ws.DeviceId})");

        if (ws.IsSpotify && reason is AudioSessionDisconnectReason.DisconnectReasonDeviceRemoval
                                   or AudioSessionDisconnectReason.DisconnectReasonFormatChanged)
        {
            RecordDiscordTrigger($"Spotify render endpoint disconnected ({reason} on \"{ws.DeviceName}\")");
            if (IsGuardEnabled)
            {
                SurfaceBluetoothCollapseHint(ws.DeviceName);
            }
        }

        TopologyChanged?.Invoke();
    }

    private void OnWatchedSessionVolumeChanged(WatchedSession ws, float volume, bool isMuted)
    {
        if (ws.IsSpotify)
        {
            LogLine($"Spotify VolumeChanged: Vol={volume:F2} Muted={isMuted} on \"{ws.DeviceName}\"");
        }
    }

    // -------------------------------------------------------------------------
    // IMMNotificationClient (Device & Default Endpoint Notifications)
    // -------------------------------------------------------------------------

    public void OnDefaultDeviceChanged(DataFlow flow, Role role, string defaultDeviceId)
    {
        string devName = GetCachedDeviceName(_enumerator, defaultDeviceId);
        LogLine($"DefaultDeviceChanged: Flow={flow} Role={role} -> \"{devName}\" ({defaultDeviceId ?? "none"})");

        if (flow == DataFlow.Render)
        {
            MaybeMitigateEndpointSwitch(role, defaultDeviceId, devName);
        }

        TopologyChanged?.Invoke();
    }

    public void OnDeviceStateChanged(string deviceId, DeviceState newState)
    {
        string devName = GetCachedDeviceName(_enumerator, deviceId);
        LogLine($"DeviceStateChanged: \"{devName}\" ({deviceId}) -> {newState}");

        if (newState != DeviceState.Active)
        {
            lock (_sync)
            {
                if (_watchedManagers.Remove(deviceId, out var mgr))
                {
                    mgr.Dispose();
                }
            }

            if (_lastSpotifyRenderDeviceId != null &&
                string.Equals(deviceId, _lastSpotifyRenderDeviceId, StringComparison.OrdinalIgnoreCase))
            {
                RecordDiscordTrigger($"Spotify render endpoint \"{devName}\" became {newState}");
                if (IsGuardEnabled)
                {
                    SurfaceBluetoothCollapseHint(devName);
                }
            }
        }
        else if (IsHandsFreeDeviceName(devName))
        {
            RecordDiscordTrigger($"Hands-free endpoint activated: \"{devName}\"");
            if (IsGuardEnabled)
            {
                SurfaceBluetoothCollapseHint(devName);
            }
        }

        TopologyChanged?.Invoke();
    }

    public void OnDeviceAdded(string pwstrDeviceId)
    {
        string devName = GetCachedDeviceName(_enumerator, pwstrDeviceId);
        LogLine($"DeviceAdded: \"{devName}\" ({pwstrDeviceId})");
        TopologyChanged?.Invoke();
    }

    public void OnDeviceRemoved(string deviceId)
    {
        _deviceNameCache.TryRemove(deviceId, out var oldName);
        LogLine($"DeviceRemoved: \"{oldName ?? deviceId}\" ({deviceId})");
        lock (_sync)
        {
            if (_watchedManagers.Remove(deviceId, out var mgr))
            {
                mgr.Dispose();
            }
        }
        TopologyChanged?.Invoke();
    }

    public void OnPropertyValueChanged(string pwstrDeviceId, PropertyKey key) { }

    // -------------------------------------------------------------------------
    // Mitigations (Strict Verification Against Real State)
    // -------------------------------------------------------------------------

    private void RecordDiscordTrigger(string description)
    {
        lock (_sync)
        {
            var now = DateTime.UtcNow;
            if ((now - _lastDiscordEventUtc).TotalSeconds > 1.5)
            {
                _currentDiscordEventId++;
            }
            _lastDiscordEventUtc = now;
            _lastDiscordEventDescription = description;
        }

        LogLine($"DiscordEvent #{_currentDiscordEventId}: {description}");
    }

    private void ApplyDuckingGuardOn()
    {
        try
        {
            int current = ReadUserDuckingPreference(out bool exists);
            lock (_sync)
            {
                if (!_duckingSaved)
                {
                    _duckingExistedBefore = exists;
                    _savedDuckingValue = current;
                    _duckingSaved = true;
                }
            }

            using var key = Registry.CurrentUser.CreateSubKey(DuckingRegistrySubKey, writable: true);
            key?.SetValue(DuckingRegistryValueName, DuckingDoNothing, RegistryValueKind.DWord);

            int verified = ReadUserDuckingPreference(out bool verifiedExists);
            LogLine($"Guard ON: saved previous UserDuckingPreference={(exists ? current.ToString() : "<unset>")}, " +
                    $"verified current={(verifiedExists ? verified.ToString() : "<unset>")}.");
        }
        catch (Exception ex)
        {
            LogLine($"Failed to set UserDuckingPreference: {ex.Message}");
        }
    }

    private void RestoreDuckingGuardOff()
    {
        bool shouldRestore;
        bool existedBefore;
        int prevVal;

        lock (_sync)
        {
            shouldRestore = _duckingSaved;
            existedBefore = _duckingExistedBefore;
            prevVal = _savedDuckingValue;
            _duckingSaved = false;
        }

        if (!shouldRestore) return;

        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(DuckingRegistrySubKey, writable: true);
            if (key != null)
            {
                if (existedBefore)
                {
                    key.SetValue(DuckingRegistryValueName, prevVal, RegistryValueKind.DWord);
                }
                else
                {
                    key.DeleteValue(DuckingRegistryValueName, throwOnMissingValue: false);
                }
            }

            int verified = ReadUserDuckingPreference(out bool verifiedExists);
            LogLine($"Guard OFF/Exit: restored UserDuckingPreference to {(verifiedExists ? verified.ToString() : "<unset>")}.");
        }
        catch (Exception ex)
        {
            LogLine($"Failed to restore UserDuckingPreference: {ex.Message}");
        }
    }

    private static int ReadUserDuckingPreference(out bool exists)
    {
        exists = false;
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(DuckingRegistrySubKey, writable: false);
            var raw = key?.GetValue(DuckingRegistryValueName);
            if (raw is int val)
            {
                exists = true;
                return val;
            }
        }
        catch { }
        return -1;
    }

    private void MaybeMitigateEndpointSwitch(Role role, string? newDefaultId, string newDefaultName)
    {
        bool guardOn;
        DateTime lastDiscordUtc;
        uint spotifyPid;
        string? intendedDeviceId;
        string? intendedDeviceName;

        lock (_sync)
        {
            guardOn = _isGuardEnabled;
            lastDiscordUtc = _lastDiscordEventUtc;
            spotifyPid = _lastSpotifyPid;
            intendedDeviceId = _lastSpotifyRenderDeviceId;
            intendedDeviceName = _lastSpotifyRenderDeviceName;
        }

        bool nearDiscord = (DateTime.UtcNow - lastDiscordUtc) <= DiscordEventWindow || _discordCaptureActive;
        if (!guardOn || !nearDiscord || spotifyPid == 0 || string.IsNullOrWhiteSpace(intendedDeviceId))
            return;

        if (string.Equals(newDefaultId, intendedDeviceId, StringComparison.OrdinalIgnoreCase))
            return;

        bool applied = RoutingService.RoutePidToDevice(spotifyPid, DataFlow.Render, intendedDeviceId);
        var audioSvc = new AudioDeviceService();
        var verifiedSession = audioSvc.GetProgramSessions(DataFlow.Render)
            .FirstOrDefault(s => s.ProcessId == spotifyPid || IsSpotifyProcess(s.ProcessName));

        string verifiedDevice = verifiedSession?.CurrentDeviceName ?? "(no active session)";
        bool verifiedMatch = verifiedSession != null &&
                             string.Equals(verifiedSession.CurrentDeviceId, intendedDeviceId, StringComparison.OrdinalIgnoreCase);

        LogLine($"EndpointSwitchMitigation: Default {role} changed to \"{newDefaultName}\" near Discord activity; " +
                $"re-asserted Spotify (PID {spotifyPid}) -> \"{intendedDeviceName}\" (Applied={applied}, " +
                $"VerifiedDevice=\"{verifiedDevice}\", Match={verifiedMatch}).");

        UpdateStatus($"Default {role} changed at {NowShort()} — re-asserted Spotify endpoint — verified on \"{verifiedDevice}\".");
    }

    private void HandleSpotifyPaused(double continuousVoiceSec, bool discordCapActive, string? discordCapDevName)
    {
        bool guardOn;
        bool autoResumeOn;
        long eventId;
        long lastResumedId;
        DateTime lastDiscordUtc;
        string lastDiscordDesc;

        lock (_sync)
        {
            guardOn = _isGuardEnabled;
            autoResumeOn = _isAutoResumeEnabled;
            eventId = _currentDiscordEventId;
            lastResumedId = _lastAutoResumedEventId;
            lastDiscordUtc = _lastDiscordEventUtc;
            lastDiscordDesc = _lastDiscordEventDescription;
        }

        double secSinceDiscordEvent = (DateTime.UtcNow - lastDiscordUtc).TotalSeconds;
        bool withinDiscordWindow = secSinceDiscordEvent >= 0 && secSinceDiscordEvent <= DiscordEventWindow.TotalSeconds;

        bool likelyDiscord30sAutoPause = !withinDiscordWindow &&
                                         discordCapActive &&
                                         continuousVoiceSec >= 27.0 &&
                                         !IsSpotifyForegroundWindow();

        if (!withinDiscordWindow && !likelyDiscord30sAutoPause)
        {
            LogLine($"Spotify paused at {NowShort()} with no nearby Discord trigger (secSinceDiscord={secSinceDiscordEvent:F1}s) — manual pause respected.");
            if (guardOn)
            {
                UpdateStatus($"Spotify paused at {NowShort()} — no Discord trigger nearby (manual pause respected).");
            }
            return;
        }

        string causeLabel = withinDiscordWindow
            ? $"within {secSinceDiscordEvent:F1}s of {lastDiscordDesc}"
            : $"after {continuousVoiceSec:F0}s continuous Discord mic activity on \"{discordCapDevName}\" (Discord linked-Spotify auto-pause)";

        LogLine($"Spotify pause correlated with Discord: {causeLabel}. Guard={guardOn}, AutoResume={autoResumeOn}");

        if (likelyDiscord30sAutoPause && guardOn)
        {
            SetHint("Discord paused Spotify after ~30s of continuous mic transmit (linked Spotify account rule). " +
                    "Use Push-to-Talk, raise Discord input sensitivity threshold, or unlink Spotify in Discord Settings > Connections to stop Discord from sending pause commands.");
        }

        if (!guardOn)
        {
            UpdateStatus($"Diagnostic: Spotify paused at {NowShort()} — {causeLabel} (Guard is OFF).");
            return;
        }

        if (!autoResumeOn)
        {
            UpdateStatus($"Spotify paused at {NowShort()} ({causeLabel}) — enable Auto-resume to resume automatically.");
            return;
        }

        if (likelyDiscord30sAutoPause)
        {
            lock (_sync)
            {
                _currentDiscordEventId++;
                eventId = _currentDiscordEventId;
                _discordContinuousVoiceStartUtc = DateTime.UtcNow;
            }
        }

        if (eventId == lastResumedId)
        {
            LogLine($"Auto-resume skipped for DiscordEvent #{eventId}: already attempted once for this event.");
            return;
        }

        if (Interlocked.CompareExchange(ref _autoResumeInFlight, 1, 0) != 0)
            return;

        lock (_sync)
        {
            _lastAutoResumedEventId = eventId;
        }

        _ = Task.Run(() => ExecuteSingleAutoResumeAsync(eventId, causeLabel));
    }

    private async Task ExecuteSingleAutoResumeAsync(long eventId, string causeLabel)
    {
        try
        {
            await Task.Delay(250).ConfigureAwait(false);

            if (IsSpotifyCurrentlyActive(out string? activeDevBefore))
            {
                LogLine($"Auto-resume #{eventId} aborted: Spotify already Active on \"{activeDevBefore}\".");
                return;
            }

            string methodUsed = SendSingleMediaPlayToSpotify();
            LogLine($"Auto-resume #{eventId}: sent {methodUsed} ({causeLabel}). Waiting to verify Core Audio state...");

            bool resumed = false;
            string? verifiedDev = null;
            for (int attempt = 0; attempt < 8; attempt++)
            {
                await Task.Delay(200).ConfigureAwait(false);
                if (IsSpotifyCurrentlyActive(out verifiedDev))
                {
                    resumed = true;
                    break;
                }
            }

            if (resumed)
            {
                lock (_sync)
                {
                    _lastSpotifyState = AudioSessionState.AudioSessionStateActive;
                }
                LogLine($"Auto-resume #{eventId} VERIFIED: Spotify session is Active again on \"{verifiedDev}\".");
                UpdateStatus($"Spotify paused at {NowShort()} — {causeLabel} — auto-resume sent ({methodUsed}) — verified Spotify Active on \"{verifiedDev}\".");
            }
            else
            {
                LogLine($"Auto-resume #{eventId} UNVERIFIED: {methodUsed} sent, but Spotify session remained Inactive.");
                UpdateStatus($"Spotify paused at {NowShort()} — {causeLabel} — auto-resume sent ({methodUsed}), Spotify still Inactive.");
            }

            TopologyChanged?.Invoke();
        }
        catch (Exception ex)
        {
            LogLine($"Auto-resume #{eventId} error: {ex.Message}");
        }
        finally
        {
            Interlocked.Exchange(ref _autoResumeInFlight, 0);
        }
    }

    private string SendSingleMediaPlayToSpotify()
    {
        IntPtr spotifyHwnd = FindSpotifyWindow();
        if (spotifyHwnd != IntPtr.Zero)
        {
            IntPtr lParam = (IntPtr)(AppCommandMediaPlay << 16);
            SendMessage(spotifyHwnd, WmAppCommand, spotifyHwnd, lParam);
            Thread.Sleep(300);
            if (IsSpotifyCurrentlyActive(out _))
            {
                return "WM_APPCOMMAND(APPCOMMAND_MEDIA_PLAY)";
            }
        }

        keybd_event(VkMediaPlayPause, 0, 0, UIntPtr.Zero);
        keybd_event(VkMediaPlayPause, 0, KeyEventfKeyUp, UIntPtr.Zero);
        return "VK_MEDIA_PLAY_PAUSE";
    }

    private bool IsSpotifyCurrentlyActive(out string? deviceName)
    {
        deviceName = null;
        var audioSvc = new AudioDeviceService();
        var sessions = audioSvc.GetProgramSessions(DataFlow.Render);
        var active = sessions.FirstOrDefault(s =>
            IsSpotifyProcess(s.ProcessName) &&
            s.State == AudioSessionState.AudioSessionStateActive);

        if (active != null)
        {
            deviceName = active.CurrentDeviceName;
            return true;
        }
        return false;
    }

    private void CheckBluetoothOrSeparateMicHint(string captureDeviceName)
    {
        if (!IsGuardEnabled) return;
        if (IsHandsFreeDeviceName(captureDeviceName))
        {
            SurfaceBluetoothCollapseHint(captureDeviceName);
        }
    }

    private void SurfaceBluetoothCollapseHint(string triggerDeviceName)
    {
        var audioSvc = new AudioDeviceService();
        var separateMic = audioSvc.GetDevices(DataFlow.Capture)
            .FirstOrDefault(d => !IsHandsFreeDeviceName(d.Name));

        if (separateMic != null)
        {
            SetHint($"Headset switched to hands-free mode (\"{triggerDeviceName}\") — route Discord's mic to \"{separateMic.Name}\" to keep stereo playback.");
        }
        else
        {
            SetHint($"Headset switched to hands-free mode (\"{triggerDeviceName}\") — route Discord's mic to a different device to keep stereo playback.");
        }
    }

    private static bool IsHandsFreeDeviceName(string? name)
    {
        if (string.IsNullOrWhiteSpace(name)) return false;
        return name.Contains("Hands-Free", StringComparison.OrdinalIgnoreCase) ||
               name.Contains("HF Audio", StringComparison.OrdinalIgnoreCase) ||
               name.Contains("Headset (", StringComparison.OrdinalIgnoreCase);
    }

    private static bool IsSpotifyProcess(string? name) =>
        !string.IsNullOrWhiteSpace(name) && name.Contains("Spotify", StringComparison.OrdinalIgnoreCase);

    private static bool IsDiscordProcess(string? name) =>
        !string.IsNullOrWhiteSpace(name) && name.Contains("Discord", StringComparison.OrdinalIgnoreCase);

    private static HashSet<int> GetProcessIdsByName(string processName)
    {
        var set = new HashSet<int>();
        try
        {
            foreach (var p in Process.GetProcessesByName(processName))
            {
                using (p) set.Add(p.Id);
            }
        }
        catch { }
        return set;
    }

    private static AudioSessionState SafeState(AudioSessionControl session)
    {
        try { return session.State; }
        catch { return AudioSessionState.AudioSessionStateExpired; }
    }

    private static IntPtr FindSpotifyWindow()
    {
        var spotifyPids = GetProcessIdsByName("Spotify");
        if (spotifyPids.Count == 0) return IntPtr.Zero;

        IntPtr found = IntPtr.Zero;
        EnumWindows((hWnd, _) =>
        {
            GetWindowThreadProcessId(hWnd, out uint pid);
            if (spotifyPids.Contains((int)pid))
            {
                var sb = new StringBuilder(128);
                GetClassName(hWnd, sb, sb.Capacity);
                if (sb.ToString().StartsWith("Chrome_WidgetWin", StringComparison.Ordinal))
                {
                    found = hWnd;
                    return false;
                }
            }
            return true;
        }, IntPtr.Zero);

        return found;
    }

    private static bool IsSpotifyForegroundWindow()
    {
        IntPtr fg = GetForegroundWindow();
        if (fg == IntPtr.Zero) return false;
        GetWindowThreadProcessId(fg, out uint pid);
        if (pid == 0) return false;
        string name = AudioDeviceService.SafeProcessName(pid);
        return IsSpotifyProcess(name);
    }

    private void UpdateStatus(string status)
    {
        CurrentStatus = status;
        LogLine($"UI Status: {status}");
        StatusChanged?.Invoke(status);
    }

    private void SetHint(string? hint)
    {
        if (string.Equals(CurrentHint, hint, StringComparison.Ordinal)) return;
        CurrentHint = hint;
        if (!string.IsNullOrWhiteSpace(hint))
        {
            LogLine($"UI Hint: {hint}");
        }
        HintChanged?.Invoke(hint);
    }

    private void LogLine(string message)
    {
        var line = $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] {message}{Environment.NewLine}";
        lock (_sync)
        {
            try
            {
                File.AppendAllText(_logFilePath, line, Encoding.UTF8);
            }
            catch { }
        }
    }

    private void ForceRestoreCaptureDip()
    {
        lock (_sync)
        {
            if (!_dipActive) return;
            try
            {
                if (_dippedSession != null)
                {
                    _dippedSession.Session.SimpleAudioVolume.Volume = _savedDiscordCapVol;
                }
            }
            catch { }
            _dipActive = false;
            _dippedSession = null;
            _discordContinuousVoiceStartUtc = null;
            _discordQuietSinceUtc = null;
        }
    }

    private static string NowShort() => DateTime.Now.ToString("HH:mm:ss");

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;

        _stopEvent.Set();
        if (!_workerThread.Join(1500))
        {
            CleanupComResources();
        }
        _stopEvent.Dispose();

        RestoreDuckingGuardOff();
        LogLine("=== SpotifyDiscordGuardService stopped ===");
    }

    // -------------------------------------------------------------------------
    // Native Win32 Interop
    // -------------------------------------------------------------------------

    private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    private static extern IntPtr SendMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);

    // -------------------------------------------------------------------------
    // Helper Holders for COM Event Lifetimes
    // -------------------------------------------------------------------------

    private sealed class WatchedDeviceManager : IDisposable
    {
        public MMDevice Device { get; }
        public AudioSessionManager Manager { get; }
        public DataFlow Flow { get; }
        public string DeviceId { get; }
        public string DeviceName { get; }
        private readonly AudioSessionManager.SessionCreatedDelegate _delegate;

        public WatchedDeviceManager(
            MMDevice device,
            AudioSessionManager manager,
            DataFlow flow,
            string deviceId,
            string deviceName,
            Action<WatchedDeviceManager, IAudioSessionControl> callback)
        {
            Device = device;
            Manager = manager;
            Flow = flow;
            DeviceId = deviceId;
            DeviceName = deviceName;
            _delegate = (_, newSession) => callback(this, newSession);
            Manager.OnSessionCreated += _delegate;
        }

        public void Dispose()
        {
            try { Manager.OnSessionCreated -= _delegate; } catch { }
            try { Device.Dispose(); } catch { }
        }
    }

    private sealed class WatchedSession : IAudioSessionEventsHandler, IDisposable
    {
        private readonly SpotifyDiscordGuardService _owner;
        public AudioSessionControl Session { get; }
        public uint Pid { get; }
        public string ProcessName { get; }
        public bool IsSpotify { get; }
        public bool IsDiscord { get; }
        public DataFlow Flow { get; }
        public string DeviceId { get; }
        public string DeviceName { get; }
        private float _lastVolume = -1f;
        private bool? _lastMuted;

        public WatchedSession(
            SpotifyDiscordGuardService owner,
            AudioSessionControl session,
            uint pid,
            string processName,
            bool isSpotify,
            bool isDiscord,
            DataFlow flow,
            string deviceId,
            string deviceName)
        {
            _owner = owner;
            Session = session;
            Pid = pid;
            ProcessName = processName;
            IsSpotify = isSpotify;
            IsDiscord = isDiscord;
            Flow = flow;
            DeviceId = deviceId;
            DeviceName = deviceName;
            Session.RegisterEventClient(this);
        }

        public void OnVolumeChanged(float volume, bool isMuted)
        {
            if (Math.Abs(volume - _lastVolume) < 0.005f && _lastMuted == isMuted) return;
            _lastVolume = volume;
            _lastMuted = isMuted;
            _owner.OnWatchedSessionVolumeChanged(this, volume, isMuted);
        }

        public void OnDisplayNameChanged(string displayName) { }
        public void OnIconPathChanged(string iconPath) { }
        public void OnChannelVolumeChanged(uint channelCount, IntPtr newVolumes, uint channelIndex) { }
        public void OnGroupingParamChanged(ref Guid groupingId) { }

        public void OnStateChanged(AudioSessionState state) =>
            _owner.OnWatchedSessionStateChanged(this, state);

        public void OnSessionDisconnected(AudioSessionDisconnectReason disconnectReason) =>
            _owner.OnWatchedSessionDisconnected(this, disconnectReason);

        public void Dispose()
        {
            try { Session.UnRegisterEventClient(this); } catch { }
            try { Session.Dispose(); } catch { }
        }
    }
}
