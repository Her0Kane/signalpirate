using System.Diagnostics;
using NAudio.CoreAudioApi;
using NAudio.CoreAudioApi.Interfaces;

namespace SignalPirate.Services;

/// <summary>One audio endpoint (a device slot in the bay).</summary>
public sealed record AudioDeviceView(
    string Id,
    string Name,
    DataFlow Flow,
    bool IsDefault,
    double VolumePercent,
    bool IsMuted)
{
    public string DisplayName => IsDefault ? $"{Name}  (default)" : Name;
    public string VolumeLabel => IsMuted ? "MUTED" : $"{(int)Math.Round(VolumePercent)}%";
    public override string ToString() => $"{DisplayName} [{VolumeLabel}]";
}

/// <summary>One running program holding an audio session (a movable block).</summary>
public sealed record ProgramSessionView(
    uint ProcessId,
    string ProcessName,
    string CurrentDeviceId,
    string CurrentDeviceName,
    DataFlow Flow,
    AudioSessionState State)
{
    public override string ToString()
    {
        var stateTag = State == AudioSessionState.AudioSessionStateActive ? "Active" : "Idle";
        return $"{ProcessName} (PID {ProcessId}, {stateTag})  →  {CurrentDeviceName}";
    }
}

/// <summary>
/// Reads the machine's real audio state through Core Audio (via NAudio).
/// Reconciles leftover WASAPI AudioSessionStateInactive ghosts left behind on
/// old endpoints after per-app rerouting so old devices never show unused sessions.
/// </summary>
public sealed class AudioDeviceService
{
    private sealed record RawSessionCandidate(
        uint Pid,
        string ProcessName,
        string DeviceId,
        string DeviceName,
        DataFlow Flow,
        AudioSessionState State,
        float Peak);

    public IReadOnlyList<AudioDeviceView> GetDevices(DataFlow flow)
    {
        using var enumerator = new MMDeviceEnumerator();
        var defaultId = SafeDefaultId(enumerator, flow, Role.Multimedia);

        var result = new List<AudioDeviceView>();
        foreach (var d in enumerator.EnumerateAudioEndPoints(flow, DeviceState.Active))
        {
            using (d)
            {
                double volPct = 100.0;
                bool muted = false;
                try
                {
                    volPct = Math.Round(d.AudioEndpointVolume.MasterVolumeLevelScalar * 100.0);
                    muted = d.AudioEndpointVolume.Mute;
                }
                catch { }

                result.Add(new AudioDeviceView(
                    d.ID, d.FriendlyName, flow, d.ID == defaultId, volPct, muted));
            }
        }
        return result;
    }

    public void SetDeviceVolume(string deviceId, double volumePercent)
    {
        if (string.IsNullOrWhiteSpace(deviceId)) return;
        float scalar = (float)Math.Clamp(volumePercent / 100.0, 0.0, 1.0);
        using var enumerator = new MMDeviceEnumerator();
        using var dev = enumerator.GetDevice(deviceId);
        dev.AudioEndpointVolume.MasterVolumeLevelScalar = scalar;
    }

    public void SetDeviceMute(string deviceId, bool muted)
    {
        if (string.IsNullOrWhiteSpace(deviceId)) return;
        using var enumerator = new MMDeviceEnumerator();
        using var dev = enumerator.GetDevice(deviceId);
        dev.AudioEndpointVolume.Mute = muted;
    }

    public IReadOnlyList<ProgramSessionView> GetProgramSessions(DataFlow flow = DataFlow.Render)
    {
        using var enumerator = new MMDeviceEnumerator();
        var defaultId = SafeDefaultId(enumerator, flow, Role.Multimedia);

        var deviceNamesById = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var byPidAndDevice = new Dictionary<(uint Pid, string DeviceId), RawSessionCandidate>();

        foreach (var device in enumerator.EnumerateAudioEndPoints(flow, DeviceState.Active))
        {
            using (device)
            {
                deviceNamesById[device.ID] = device.FriendlyName;

                SessionCollection? sessions = null;
                try
                {
                    sessions = device.AudioSessionManager?.Sessions;
                }
                catch
                {
                    continue;
                }
                if (sessions == null) continue;

                for (int i = 0; i < sessions.Count; i++)
                {
                    var session = sessions[i];
                    if (session.IsSystemSoundsSession) continue;

                    var state = session.State;
                    if (state == AudioSessionState.AudioSessionStateExpired) continue;

                    var pid = session.GetProcessID;
                    if (pid == 0 || !TryGetAliveProcessName(pid, out string procName)) continue;

                    float peak = 0f;
                    try { peak = session.AudioMeterInformation.MasterPeakValue; } catch { }

                    var key = (pid, device.ID);
                    if (byPidAndDevice.TryGetValue(key, out var existing))
                    {
                        var mergedState = (state == AudioSessionState.AudioSessionStateActive)
                            ? AudioSessionState.AudioSessionStateActive
                            : existing.State;
                        var mergedPeak = Math.Max(existing.Peak, peak);
                        byPidAndDevice[key] = existing with { State = mergedState, Peak = mergedPeak };
                    }
                    else
                    {
                        byPidAndDevice[key] = new RawSessionCandidate(
                            pid, procName, device.ID, device.FriendlyName, flow, state, peak);
                    }
                }
            }
        }

        // Pass 1 (per-PID): prune stale Inactive sessions left on previous devices after rerouting.
        var stage1 = new List<ProgramSessionView>();
        foreach (var group in byPidAndDevice.Values.GroupBy(c => c.Pid))
        {
            uint pid = group.Key;
            var candidates = group.ToList();
            string? persistedId = RoutingService.GetPersistedDeviceId(pid, flow, Role.Multimedia)
                               ?? RoutingService.GetPersistedDeviceId(pid, flow, Role.Console);
            bool hasValidPersisted = !string.IsNullOrWhiteSpace(persistedId) &&
                                     deviceNamesById.ContainsKey(persistedId);

            var activeCandidates = candidates
                .Where(c => c.State == AudioSessionState.AudioSessionStateActive)
                .ToList();

            if (activeCandidates.Count > 0)
            {
                bool activeOnPersisted = hasValidPersisted &&
                    activeCandidates.Any(c => string.Equals(c.DeviceId, persistedId, StringComparison.OrdinalIgnoreCase));

                foreach (var ac in activeCandidates)
                {
                    // Drop silent unclosed handle on old device once stream is Active on persisted target.
                    if (activeOnPersisted &&
                        !string.Equals(ac.DeviceId, persistedId, StringComparison.OrdinalIgnoreCase) &&
                        ac.Peak < 0.0001f)
                    {
                        continue;
                    }

                    stage1.Add(new ProgramSessionView(
                        ac.Pid, ac.ProcessName, ac.DeviceId, ac.DeviceName, ac.Flow, ac.State));
                }
            }
            else
            {
                // All sessions for this PID are Inactive -> emit at most ONE entry on its effective target device.
                var chosen = candidates[0];
                string targetDevId = chosen.DeviceId;
                string targetDevName = chosen.DeviceName;

                if (hasValidPersisted && persistedId != null)
                {
                    targetDevId = persistedId;
                    targetDevName = deviceNamesById[persistedId];
                    var match = candidates.FirstOrDefault(c =>
                        string.Equals(c.DeviceId, persistedId, StringComparison.OrdinalIgnoreCase));
                    if (match != null) chosen = match;
                }
                else if (candidates.Count > 1 && defaultId != null && deviceNamesById.TryGetValue(defaultId, out var defName))
                {
                    targetDevId = defaultId;
                    targetDevName = defName;
                    var match = candidates.FirstOrDefault(c =>
                        string.Equals(c.DeviceId, defaultId, StringComparison.OrdinalIgnoreCase));
                    if (match != null) chosen = match;
                }

                stage1.Add(new ProgramSessionView(
                    chosen.Pid, chosen.ProcessName, targetDevId, targetDevName, chosen.Flow, chosen.State));
            }
        }

        // Pass 2 (same process name): hide extra Inactive sibling-PID ghosts when the app already has an Active stream.
        var finalSessions = new List<ProgramSessionView>();
        for (int i = 0; i < stage1.Count; i++)
        {
            var cur = stage1[i];
            if (cur.State != AudioSessionState.AudioSessionStateActive)
            {
                bool hasActiveSibling = stage1.Any(other =>
                    other != cur &&
                    string.Equals(other.ProcessName, cur.ProcessName, StringComparison.OrdinalIgnoreCase) &&
                    other.State == AudioSessionState.AudioSessionStateActive);

                bool hasEarlierIdleSibling = stage1.Take(i).Any(other =>
                    string.Equals(other.ProcessName, cur.ProcessName, StringComparison.OrdinalIgnoreCase) &&
                    other.State != AudioSessionState.AudioSessionStateActive);

                if (hasActiveSibling || hasEarlierIdleSibling)
                    continue;
            }
            finalSessions.Add(cur);
        }

        return finalSessions
            .OrderByDescending(s => s.State == AudioSessionState.AudioSessionStateActive)
            .ThenBy(s => s.ProcessName, StringComparer.OrdinalIgnoreCase)
            .ToList();
    }

    public static string? SafeDefaultId(MMDeviceEnumerator enumerator, DataFlow flow, Role role)
    {
        try
        {
            using var device = enumerator.GetDefaultAudioEndpoint(flow, role);
            return device.ID;
        }
        catch
        {
            return null;
        }
    }

    public static string SafeDeviceName(MMDeviceEnumerator enumerator, string? deviceId)
    {
        if (string.IsNullOrWhiteSpace(deviceId)) return "(none)";
        try
        {
            using var dev = enumerator.GetDevice(deviceId);
            return dev.FriendlyName;
        }
        catch
        {
            return deviceId;
        }
    }

    public static bool TryGetAliveProcessName(uint pid, out string processName)
    {
        processName = string.Empty;
        if (pid == 0) return false;
        try
        {
            using var process = Process.GetProcessById((int)pid);
            if (process.HasExited) return false;
            processName = process.ProcessName;
            return true;
        }
        catch
        {
            return false;
        }
    }

    public static string SafeProcessName(uint pid)
    {
        if (pid == 0) return "SystemSounds";
        return TryGetAliveProcessName(pid, out var name) ? name : $"PID {pid}";
    }
}
