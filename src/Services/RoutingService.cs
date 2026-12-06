using System.Runtime.InteropServices;
using NAudio.CoreAudioApi;

namespace SignalPirate.Services;

/// <summary>
/// Changes routing through the Windows Core Audio policy layer:
///   - Default-device switching via IPolicyConfig (Console, Multimedia, Communications).
///   - Per-app endpoint assignment via Windows.Media.Internal.AudioPolicyConfig
///     (IAudioPolicyConfigFactory, verified empirically on Windows 11 Build 26300).
/// Callers must always re-read real session/device state via AudioDeviceService afterward.
/// </summary>
public static class RoutingService
{
    private const string DevInterfaceAudioRender = "{e6327cad-dcec-4949-ae8a-991e976a79d2}";
    private const string DevInterfaceAudioCapture = "{2eef81be-33fa-4800-9670-1cd474972c3f}";

    private static readonly Guid IidAudioPolicyConfig21H2 = new("ab3d4648-e242-459f-b02f-541c70306324");
    private static readonly Guid IidAudioPolicyConfigDownlevel = new("2a59116d-6c4f-45e0-a74f-707e3fef9258");

    [DllImport("combase.dll", PreserveSig = true)]
    private static extern int WindowsCreateString(
        [MarshalAs(UnmanagedType.LPWStr)] string sourceString,
        uint length,
        out IntPtr hstring);

    [DllImport("combase.dll", PreserveSig = true)]
    private static extern int WindowsDeleteString(IntPtr hstring);

    [DllImport("combase.dll", PreserveSig = true)]
    private static extern IntPtr WindowsGetStringRawBuffer(IntPtr hstring, out uint length);

    [DllImport("combase.dll", PreserveSig = true)]
    private static extern int RoGetActivationFactory(
        IntPtr activatableClassId,
        ref Guid iid,
        out IntPtr factory);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int SetPersistedDefaultAudioEndpointDelegate(
        IntPtr self, uint processId, DataFlow flow, Role role, IntPtr deviceIdHString);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    private delegate int GetPersistedDefaultAudioEndpointDelegate(
        IntPtr self, uint processId, DataFlow flow, Role role, out IntPtr deviceIdHString);

    /// <summary>Set the default playback or recording device for all three roles.</summary>
    public static void SetDefaultDevice(AudioDeviceView device)
    {
        var policy = CreatePolicyConfig();
        foreach (var role in new[] { Role.Console, Role.Multimedia, Role.Communications })
        {
            Marshal.ThrowExceptionForHR(policy.SetDefaultEndpoint(device.Id, role));
        }
    }

    /// <summary>Assign one program's audio endpoint through AudioPolicyConfig.</summary>
    public static bool RouteProgramToDevice(ProgramSessionView session, AudioDeviceView device)
    {
        return RoutePidToDevice(session.ProcessId, device.Flow, device.Id);
    }

    /// <summary>
    /// Persist per-process default endpoint for Console, Multimedia, and Communications roles.
    /// Pass null/empty deviceId to clear per-app override back to system default.
    /// </summary>
    public static bool RoutePidToDevice(uint processId, DataFlow flow, string? deviceId)
    {
        if (processId == 0) return false;
        if (!TryAcquirePolicyFactory(out IntPtr factory, out int setSlot, out _))
            return false;

        IntPtr hDev = IntPtr.Zero;
        try
        {
            if (!string.IsNullOrWhiteSpace(deviceId))
            {
                var ifaceGuid = flow == DataFlow.Render ? DevInterfaceAudioRender : DevInterfaceAudioCapture;
                var swdPath = $@"\\?\SWD#MMDEVAPI#{deviceId}#{ifaceGuid}";
                if (WindowsCreateString(swdPath, (uint)swdPath.Length, out hDev) != 0)
                    return false;
            }

            IntPtr vtbl = Marshal.ReadIntPtr(factory);
            var setFn = Marshal.GetDelegateForFunctionPointer<SetPersistedDefaultAudioEndpointDelegate>(
                Marshal.ReadIntPtr(vtbl, setSlot * IntPtr.Size));

            int hrConsole = setFn(factory, processId, flow, Role.Console, hDev);
            int hrMulti = setFn(factory, processId, flow, Role.Multimedia, hDev);
            int hrComm = setFn(factory, processId, flow, Role.Communications, hDev);

            return hrConsole == 0 || hrMulti == 0 || hrComm == 0;
        }
        finally
        {
            if (hDev != IntPtr.Zero) WindowsDeleteString(hDev);
            Marshal.Release(factory);
        }
    }

    /// <summary>Read the persisted per-process endpoint ID (unwrapped MMDevice ID), or null if following system default.</summary>
    public static string? GetPersistedDeviceId(uint processId, DataFlow flow, Role role = Role.Multimedia)
    {
        if (processId == 0) return null;
        if (!TryAcquirePolicyFactory(out IntPtr factory, out _, out int getSlot))
            return null;

        IntPtr outHstr = IntPtr.Zero;
        try
        {
            IntPtr vtbl = Marshal.ReadIntPtr(factory);
            var getFn = Marshal.GetDelegateForFunctionPointer<GetPersistedDefaultAudioEndpointDelegate>(
                Marshal.ReadIntPtr(vtbl, getSlot * IntPtr.Size));

            int hr = getFn(factory, processId, flow, role, out outHstr);
            if (hr != 0 || outHstr == IntPtr.Zero) return null;

            var raw = Marshal.PtrToStringUni(WindowsGetStringRawBuffer(outHstr, out _));
            if (string.IsNullOrWhiteSpace(raw)) return null;

            // Format: \\?\SWD#MMDEVAPI#{0.0.0.00000000}.{guid}#{iface-guid}
            const string prefix = @"\\?\SWD#MMDEVAPI#";
            if (raw.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            {
                var rest = raw.Substring(prefix.Length);
                int hashIdx = rest.IndexOf('#');
                return hashIdx > 0 ? rest.Substring(0, hashIdx) : rest;
            }
            return raw;
        }
        finally
        {
            if (outHstr != IntPtr.Zero) WindowsDeleteString(outHstr);
            Marshal.Release(factory);
        }
    }

    private static bool TryAcquirePolicyFactory(out IntPtr factory, out int setSlot, out int getSlot)
    {
        factory = IntPtr.Zero;
        setSlot = 0;
        getSlot = 0;

        const string className = "Windows.Media.Internal.AudioPolicyConfig";
        if (WindowsCreateString(className, (uint)className.Length, out IntPtr hCls) != 0)
            return false;

        try
        {
            Guid iid21H2 = IidAudioPolicyConfig21H2;
            if (RoGetActivationFactory(hCls, ref iid21H2, out factory) == 0 && factory != IntPtr.Zero)
            {
                setSlot = 25;
                getSlot = 26;
                return true;
            }

            Guid iidDown = IidAudioPolicyConfigDownlevel;
            if (RoGetActivationFactory(hCls, ref iidDown, out factory) == 0 && factory != IntPtr.Zero)
            {
                setSlot = 24;
                getSlot = 25;
                return true;
            }

            return false;
        }
        finally
        {
            WindowsDeleteString(hCls);
        }
    }

    private static IPolicyConfig CreatePolicyConfig()
    {
        var type = Type.GetTypeFromCLSID(new Guid("870af99c-171d-4f9e-af0d-e63df40c2bc9"))
            ?? throw new InvalidOperationException("PolicyConfigClient COM class not available.");
        return (IPolicyConfig)Activator.CreateInstance(type)!;
    }
}

/// <summary>
/// Community-standard IPolicyConfig definition (IUnknown, preserve-sig).
/// Method order is contractual — do not reorder.
/// </summary>
[ComImport]
[Guid("f8679f50-850a-41cf-9c72-430f290290c8")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IPolicyConfig
{
    [PreserveSig] int GetMixFormat(string pszDeviceName, IntPtr ppFormat);
    [PreserveSig] int GetDeviceFormat(string pszDeviceName, int bDefault, IntPtr ppFormat);
    [PreserveSig] int ResetDeviceFormat(string pszDeviceName);
    [PreserveSig] int SetDeviceFormat(string pszDeviceName, IntPtr pEndpointFormat, IntPtr pMixFormat);
    [PreserveSig] int GetProcessingPeriod(string pszDeviceName, int bDefault, IntPtr pmftDefaultPeriod, IntPtr pmftMinimumPeriod);
    [PreserveSig] int SetProcessingPeriod(string pszDeviceName, IntPtr pmftPeriod);
    [PreserveSig] int GetShareMode(string pszDeviceName, IntPtr pMode);
    [PreserveSig] int SetShareMode(string pszDeviceName, IntPtr mode);
    [PreserveSig] int GetPropertyValue(string pszDeviceName, IntPtr key, IntPtr pv);
    [PreserveSig] int SetPropertyValue(string pszDeviceName, IntPtr key, IntPtr pv);
    [PreserveSig] int SetDefaultEndpoint(string pszDeviceName, Role role);
    [PreserveSig] int SetEndpointVisibility(string pszDeviceName, int bVisible);
}
