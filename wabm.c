/*
 * SignalPirate (wabm.c)
 *
 * A native Win32 / WASAPI visual audio patch bay:
 *   - Displays active Output (Render) and Input (Capture) audio devices as bays.
 *   - Displays running per-app audio sessions as draggable blocks with real icons,
 *     live volume bars, mute state, and real-time peak meters.
 *   - Drag any app block to another device bay to reroute its audio in real time
 *     via Windows' IAudioPolicyConfigFactory per-app endpoint routing API.
 *   - Scroll wheel over an app block adjusts volume; right-click opens routing/mute menu.
 *
 * Build with MSVC (x64 Native Tools / vcvars64.bat):
 *   cl /nologo /W3 /O2 /DUNICODE /D_UNICODE wabm.c /Fe:SignalPirate.exe ^
 *      ole32.lib runtimeobject.lib user32.lib gdi32.lib shell32.lib ^
 *      comctl32.lib propsys.lib psapi.lib dwmapi.lib /link /SUBSYSTEM:WINDOWS
 */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define INITGUID

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <psapi.h>
#include <dwmapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <math.h>

/* -------------------------------------------------------------------------- */
/* Constants & Limits                                                         */
/* -------------------------------------------------------------------------- */

#define MAX_DEVICES          32
#define MAX_APPS             128
#define REFRESH_TIMER_ID     1
#define REFRESH_INTERVAL_MS  250
#define GUARD_TIMER_ID       2
#define GUARD_INTERVAL_MS    100

/* Discord auto-pauses linked Spotify accounts after 30.0s of continuous voice transmit.
 * We opportunistically dip Discord's capture session gain for 500ms during a low-voice
 * moment after 14.0s, or unconditionally at 23.5s (well before the 30.0s cutoff). */
#define GUARD_SOFT_STREAK_MS 14000ULL
#define GUARD_HARD_STREAK_MS 23500ULL
#define GUARD_DIP_MS         500ULL
#define GUARD_QUIET_RESET_MS 750ULL

#define TOPBAR_H             56
#define STATUSBAR_H          28
#define BAY_PAD              16
#define BAY_GAP              14
#define BAY_MIN_W            240
#define BAY_MAX_W            320
#define BAY_HEADER_H         88
#define APP_CARD_H           66
#define APP_CARD_GAP         8
#define APP_ICON_SIZE        32

#define IDI_APPICON          1      /* SignalPirate icon, see signalpirate.rc */

#define IDM_MUTE             1001
#define IDM_RESET_DEFAULT    1002
#define IDM_VOL_100          1003
#define IDM_VOL_50           1004
#define IDM_VOL_25           1005
#define IDM_ROUTE_BASE       2000

/* Dark Explorer / Patch Bay Palette */
#define COL_BG               RGB(22, 24, 29)
#define COL_TOPBAR           RGB(29, 32, 39)
#define COL_STATUSBAR        RGB(26, 28, 34)
#define COL_BAY_BG           RGB(32, 36, 44)
#define COL_BAY_HEADER       RGB(38, 43, 53)
#define COL_BAY_BORDER       RGB(56, 62, 76)
#define COL_BAY_DROP_BG      RGB(34, 52, 68)
#define COL_BAY_DROP_BORDER  RGB(76, 194, 255)
#define COL_CARD_BG          RGB(44, 49, 60)
#define COL_CARD_HOVER       RGB(54, 60, 74)
#define COL_CARD_BORDER      RGB(68, 75, 92)
#define COL_TEXT_PRIMARY     RGB(238, 241, 246)
#define COL_TEXT_MUTED       RGB(148, 157, 174)
#define COL_ACCENT           RGB(76, 194, 255)
#define COL_ACCENT_DARK      RGB(35, 118, 168)
#define COL_GREEN            RGB(78, 208, 128)
#define COL_AMBER            RGB(245, 184, 65)
#define COL_RED              RGB(238, 92, 92)
#define COL_BTN_BG           RGB(46, 52, 64)
#define COL_BTN_HOVER        RGB(60, 68, 84)
#define COL_BTN_ACTIVE       RGB(42, 120, 176)
#define COL_BTN_GUARD_ON     RGB(32, 118, 78)

/* -------------------------------------------------------------------------- */
/* Standard Windows Core Audio / WASAPI GUIDs                                 */
/* -------------------------------------------------------------------------- */

const CLSID CLSID_MMDeviceEnumerator =
    { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
const IID IID_IMMDeviceEnumerator =
    { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
const IID IID_IAudioSessionManager2 =
    { 0x77aa99a0, 0x1bd6, 0x484f, { 0x8b, 0xc7, 0x2c, 0x65, 0x4c, 0x9a, 0x9b, 0x6f } };
const IID IID_IAudioSessionControl2 =
    { 0xbfb7ff88, 0x7239, 0x4fc9, { 0x8f, 0xa2, 0x07, 0xc9, 0x50, 0xbe, 0x9c, 0x6d } };
const IID IID_ISimpleAudioVolume =
    { 0x87ce5498, 0x68d6, 0x44e5, { 0x92, 0x15, 0x6d, 0xa4, 0x7e, 0xf8, 0x83, 0xd8 } };
const IID IID_IAudioMeterInformation =
    { 0xc02216f6, 0x8c67, 0x4b5b, { 0x9d, 0x00, 0xd0, 0x08, 0xe7, 0x3e, 0x00, 0x64 } };
const IID IID_IAudioEndpointVolume =
    { 0x5cdf2c82, 0x841e, 0x4546, { 0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a } };

/* -------------------------------------------------------------------------- */
/* Windows Per-App Audio Routing (IAudioPolicyConfigFactory)                  */
/* -------------------------------------------------------------------------- */

/* Win10 21H2 / Win11 IID: {ab3d4648-e242-459f-b02f-541c70306324} */
static const GUID IID_IAudioPolicyConfigFactory_21H2 =
    { 0xab3d4648, 0xe242, 0x459f, { 0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24 } };

/* Win10 1803-21H1 IID: {2a59116d-6c4f-45e0-a74f-707e3fef9258} */
static const GUID IID_IAudioPolicyConfigFactory_Downlevel =
    { 0x2a59116d, 0x6c4f, 0x45e0, { 0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58 } };

typedef HRESULT (STDMETHODCALLTYPE *PFN_SetPersistedDefaultAudioEndpoint)(
    void *This, UINT32 processId, EDataFlow flow, ERole role, HSTRING deviceId);
typedef HRESULT (STDMETHODCALLTYPE *PFN_GetPersistedDefaultAudioEndpoint)(
    void *This, UINT32 processId, EDataFlow flow, ERole role, HSTRING *deviceId);
typedef HRESULT (STDMETHODCALLTYPE *PFN_ClearAllPersistedApplicationDefaultEndpoints)(
    void *This);

typedef struct AudioPolicyBridge {
    IUnknown *factory;
    int is21H2; /* 1 => slots 25/26/27, 0 => slots 24/25/26 */
} AudioPolicyBridge;

static AudioPolicyBridge g_policy = { NULL, 0 };

static BOOL PolicyBridge_Init(void) {
    HSTRING className = NULL;
    const wchar_t *name = L"Windows.Media.Internal.AudioPolicyConfig";
    HRESULT hr = WindowsCreateString(name, (UINT32)wcslen(name), &className);
    if (FAILED(hr)) return FALSE;

    void *ptr = NULL;
    hr = RoGetActivationFactory(className, &IID_IAudioPolicyConfigFactory_21H2, &ptr);
    if (SUCCEEDED(hr) && ptr) {
        g_policy.factory = (IUnknown *)ptr;
        g_policy.is21H2 = 1;
        WindowsDeleteString(className);
        return TRUE;
    }

    hr = RoGetActivationFactory(className, &IID_IAudioPolicyConfigFactory_Downlevel, &ptr);
    if (SUCCEEDED(hr) && ptr) {
        g_policy.factory = (IUnknown *)ptr;
        g_policy.is21H2 = 0;
        WindowsDeleteString(className);
        return TRUE;
    }

    WindowsDeleteString(className);
    return FALSE;
}

static void PolicyBridge_Shutdown(void) {
    if (g_policy.factory) {
        IUnknown_Release(g_policy.factory);
        g_policy.factory = NULL;
    }
}

static HRESULT PolicyBridge_RoutePid(UINT32 pid, EDataFlow flow, const wchar_t *deviceId) {
    if (!g_policy.factory) return E_NOTIMPL;

    void **vtable = *(void ***)g_policy.factory;
    int slot = g_policy.is21H2 ? 25 : 24;
    PFN_SetPersistedDefaultAudioEndpoint fn =
        (PFN_SetPersistedDefaultAudioEndpoint)vtable[slot];

    HSTRING hDev = NULL;
    if (deviceId && deviceId[0] != L'\0') {
        wchar_t swdPath[512];
        const wchar_t *ifaceGuid = (flow == eRender)
            ? L"{e6327cad-dcec-4949-ae8a-991e976a79d2}"
            : L"{2eef81be-33fa-4800-9670-1cd474972c3f}";
        _snwprintf(swdPath, 512, L"\\\\?\\SWD#MMDEVAPI#%s#%s", deviceId, ifaceGuid);
        swdPath[511] = L'\0';
        HRESULT hrStr = WindowsCreateString(swdPath, (UINT32)wcslen(swdPath), &hDev);
        if (FAILED(hrStr)) return hrStr;
    }

    HRESULT hr1 = fn(g_policy.factory, pid, flow, eConsole, hDev);
    HRESULT hr2 = fn(g_policy.factory, pid, flow, eMultimedia, hDev);
    fn(g_policy.factory, pid, flow, eCommunications, hDev);

    if (hDev) WindowsDeleteString(hDev);
    return SUCCEEDED(hr1) ? hr1 : hr2;
}

static BOOL PolicyBridge_GetPersistedDeviceId(
    UINT32 pid, EDataFlow flow, wchar_t *outDevId, size_t outCap)
{
    if (outDevId && outCap > 0) outDevId[0] = L'\0';
    if (!g_policy.factory || pid == 0 || !outDevId || outCap == 0) return FALSE;

    void **vtable = *(void ***)g_policy.factory;
    int slot = g_policy.is21H2 ? 26 : 25;
    PFN_GetPersistedDefaultAudioEndpoint fn =
        (PFN_GetPersistedDefaultAudioEndpoint)vtable[slot];

    ERole roles[2] = { eMultimedia, eConsole };
    for (int r = 0; r < 2; r++) {
        HSTRING hDev = NULL;
        HRESULT hr = fn(g_policy.factory, pid, flow, roles[r], &hDev);
        if (SUCCEEDED(hr) && hDev) {
            UINT32 rawLen = 0;
            const wchar_t *raw = WindowsGetStringRawBuffer(hDev, &rawLen);
            if (raw && rawLen > 0) {
                /* Format: \\?\SWD#MMDEVAPI#{0.0.0.00000000}.{guid}#{iface-guid} */
                const wchar_t *prefix = L"\\\\?\\SWD#MMDEVAPI#";
                size_t prefLen = wcslen(prefix);
                if (_wcsnicmp(raw, prefix, prefLen) == 0) {
                    const wchar_t *start = raw + prefLen;
                    const wchar_t *hash = wcschr(start, L'#');
                    size_t copyLen = hash ? (size_t)(hash - start) : wcslen(start);
                    if (copyLen >= outCap) copyLen = outCap - 1;
                    wcsncpy(outDevId, start, copyLen);
                    outDevId[copyLen] = L'\0';
                } else {
                    wcsncpy(outDevId, raw, outCap - 1);
                    outDevId[outCap - 1] = L'\0';
                }
                WindowsDeleteString(hDev);
                return (outDevId[0] != L'\0');
            }
            WindowsDeleteString(hDev);
        }
    }
    return FALSE;
}

static HRESULT PolicyBridge_ClearAll(void) {
    if (!g_policy.factory) return E_NOTIMPL;
    void **vtable = *(void ***)g_policy.factory;
    int slot = g_policy.is21H2 ? 27 : 26;
    PFN_ClearAllPersistedApplicationDefaultEndpoints fn =
        (PFN_ClearAllPersistedApplicationDefaultEndpoints)vtable[slot];
    return fn(g_policy.factory);
}

/* -------------------------------------------------------------------------- */
/* Data Model                                                                 */
/* -------------------------------------------------------------------------- */

typedef struct AudioDeviceInfo {
    wchar_t id[256];
    wchar_t name[256];
    BOOL isDefault;
    BOOL hasVolume;
    BOOL muted;
    float volume; /* 0.0f .. 1.0f */
    float peak;   /* 0.0f .. 1.0f */
    RECT bayRect;
    RECT sliderRect;
    RECT muteRect;
} AudioDeviceInfo;

typedef struct AppSessionInfo {
    DWORD pid;
    int deviceIndex;
    wchar_t name[128];
    wchar_t exePath[MAX_PATH];
    float volume;      /* 0.0f .. 1.0f */
    float peak;        /* 0.0f .. 1.0f */
    BOOL muted;
    BOOL active;
    HICON icon;
    RECT cardRect;
} AppSessionInfo;

typedef struct IconCacheEntry {
    wchar_t exePath[MAX_PATH];
    HICON icon;
} IconCacheEntry;

typedef struct AppState {
    HWND hwnd;
    IMMDeviceEnumerator *enumerator;
    EDataFlow currentFlow; /* eRender or eCapture */

    AudioDeviceInfo devices[MAX_DEVICES];
    int deviceCount;

    AppSessionInfo apps[MAX_APPS];
    int appCount;

    IconCacheEntry iconCache[MAX_APPS];
    int iconCacheCount;

    /* Layout / Scrolling */
    int scrollX;
    int maxScrollX;

    /* Interaction */
    int hoverApp;
    int hoverDeviceSlider;
    int hoverDeviceMute;
    int draggingDeviceSlider;
    int draggingApp;
    POINT dragStartPt;
    POINT dragCurPt;
    POINT dragOffset;
    BOOL isDragging;
    int dropTargetDevice;

    /* Topbar buttons */
    RECT btnOutputs;
    RECT btnInputs;
    RECT btnGuard;
    RECT btnRefresh;
    RECT btnResetAll;
    int hoverBtn; /* 0=none, 1=out, 2=in, 3=ref, 4=reset, 5=guard */

    /* Fonts */
    HFONT fontTitle;
    HFONT fontHeader;
    HFONT fontBody;
    HFONT fontSmall;

    wchar_t statusText[256];
} AppState;

static AppState g_app = { 0 };

/* -------------------------------------------------------------------------- */
/* Icon & Process Helpers                                                     */
/* -------------------------------------------------------------------------- */

static HICON GetCachedAppIcon(const wchar_t *exePath) {
    if (!exePath || exePath[0] == L'\0') return NULL;

    for (int i = 0; i < g_app.iconCacheCount; i++) {
        if (_wcsicmp(g_app.iconCache[i].exePath, exePath) == 0) {
            return g_app.iconCache[i].icon;
        }
    }

    SHFILEINFOW sfi;
    ZeroMemory(&sfi, sizeof(sfi));
    HICON icon = NULL;
    if (SHGetFileInfoW(exePath, 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON)) {
        icon = sfi.hIcon;
    }

    if (icon && g_app.iconCacheCount < MAX_APPS) {
        wcsncpy(g_app.iconCache[g_app.iconCacheCount].exePath, exePath, MAX_PATH - 1);
        g_app.iconCache[g_app.iconCacheCount].icon = icon;
        g_app.iconCacheCount++;
    }
    return icon;
}

static void FreeIconCache(void) {
    for (int i = 0; i < g_app.iconCacheCount; i++) {
        if (g_app.iconCache[i].icon) {
            DestroyIcon(g_app.iconCache[i].icon);
        }
    }
    g_app.iconCacheCount = 0;
}

static void GetProcessDisplayInfo(DWORD pid, wchar_t *outName, size_t nameCap,
                                  wchar_t *outExe, size_t exeCap) {
    outName[0] = L'\0';
    outExe[0] = L'\0';

    if (pid == 0) {
        wcsncpy(outName, L"System Sounds", nameCap - 1);
        return;
    }

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hProc) {
        DWORD sz = (DWORD)exeCap;
        if (QueryFullProcessImageNameW(hProc, 0, outExe, &sz)) {
            const wchar_t *slash = wcsrchr(outExe, L'\\');
            const wchar_t *base = slash ? (slash + 1) : outExe;
            wcsncpy(outName, base, nameCap - 1);
            outName[nameCap - 1] = L'\0';
            /* Strip .exe extension for cleaner labels */
            size_t len = wcslen(outName);
            if (len > 4 && _wcsicmp(outName + len - 4, L".exe") == 0) {
                outName[len - 4] = L'\0';
            }
        }
        CloseHandle(hProc);
    }

    if (outName[0] == L'\0') {
        _snwprintf(outName, nameCap, L"PID %lu", (unsigned long)pid);
    }
}

static BOOL IsProcessAlive(DWORD pid) {
    if (pid == 0) return FALSE;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return FALSE;
    DWORD exitCode = 0;
    BOOL alive = (GetExitCodeProcess(hProc, &exitCode) && exitCode == STILL_ACTIVE);
    CloseHandle(hProc);
    return alive;
}

static int FindDeviceIndexById(const wchar_t *deviceId) {
    if (!deviceId || deviceId[0] == L'\0') return -1;
    for (int d = 0; d < g_app.deviceCount; d++) {
        if (_wcsicmp(g_app.devices[d].id, deviceId) == 0) {
            return d;
        }
    }
    return -1;
}

static HRESULT RouteAppAndSiblings(const AppSessionInfo *targetApp, EDataFlow flow, const wchar_t *deviceId) {
    if (!targetApp) return E_INVALIDARG;
    HRESULT hr = PolicyBridge_RoutePid(targetApp->pid, flow, deviceId);

    if (targetApp->exePath[0] != L'\0') {
        for (int i = 0; i < g_app.appCount; i++) {
            if (g_app.apps[i].pid != targetApp->pid &&
                g_app.apps[i].exePath[0] != L'\0' &&
                _wcsicmp(g_app.apps[i].exePath, targetApp->exePath) == 0) {
                PolicyBridge_RoutePid(g_app.apps[i].pid, flow, deviceId);
            }
        }
    }
    return hr;
}

/* -------------------------------------------------------------------------- */
/* WASAPI Enumeration & Live Control                                          */
/* -------------------------------------------------------------------------- */

static void RefreshAudioState(void) {
    if (!g_app.enumerator) return;

    g_app.deviceCount = 0;
    g_app.appCount = 0;

    AppSessionInfo rawApps[MAX_APPS];
    int rawCount = 0;
    int defaultDevIdx = -1;

    /* Identify default device ID */
    wchar_t defaultId[256] = { 0 };
    IMMDevice *pDefDev = NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(
            g_app.enumerator, g_app.currentFlow, eMultimedia, &pDefDev)) && pDefDev) {
        LPWSTR idStr = NULL;
        if (SUCCEEDED(IMMDevice_GetId(pDefDev, &idStr)) && idStr) {
            wcsncpy(defaultId, idStr, 255);
            CoTaskMemFree(idStr);
        }
        IMMDevice_Release(pDefDev);
    }

    IMMDeviceCollection *pCol = NULL;
    HRESULT hr = IMMDeviceEnumerator_EnumAudioEndpoints(
        g_app.enumerator, g_app.currentFlow, DEVICE_STATE_ACTIVE, &pCol);
    if (FAILED(hr) || !pCol) return;

    UINT count = 0;
    IMMDeviceCollection_GetCount(pCol, &count);

    for (UINT i = 0; i < count && g_app.deviceCount < MAX_DEVICES; i++) {
        IMMDevice *pDev = NULL;
        if (FAILED(IMMDeviceCollection_Item(pCol, i, &pDev)) || !pDev) continue;

        AudioDeviceInfo *dev = &g_app.devices[g_app.deviceCount];
        ZeroMemory(dev, sizeof(*dev));

        LPWSTR idStr = NULL;
        if (SUCCEEDED(IMMDevice_GetId(pDev, &idStr)) && idStr) {
            wcsncpy(dev->id, idStr, 255);
            CoTaskMemFree(idStr);
        }

        IPropertyStore *pStore = NULL;
        if (SUCCEEDED(IMMDevice_OpenPropertyStore(pDev, STGM_READ, &pStore)) && pStore) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(IPropertyStore_GetValue(pStore, &PKEY_Device_FriendlyName, &pv))) {
                if (pv.vt == VT_LPWSTR && pv.pwszVal) {
                    wcsncpy(dev->name, pv.pwszVal, 255);
                }
                PropVariantClear(&pv);
            }
            IPropertyStore_Release(pStore);
        }
        if (dev->name[0] == L'\0') {
            wcsncpy(dev->name, L"Audio Device", 255);
        }

        dev->isDefault = (wcscmp(dev->id, defaultId) == 0);
        dev->volume = 1.0f;
        dev->muted = FALSE;
        dev->hasVolume = FALSE;
        dev->peak = 0.0f;

        IAudioEndpointVolume *pEndptVol = NULL;
        if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioEndpointVolume,
                                         CLSCTX_ALL, NULL, (void **)&pEndptVol)) && pEndptVol) {
            float ev = 1.0f;
            BOOL em = FALSE;
            if (SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(pEndptVol, &ev))) {
                dev->volume = ev;
                dev->hasVolume = TRUE;
            }
            if (SUCCEEDED(IAudioEndpointVolume_GetMute(pEndptVol, &em))) {
                dev->muted = em;
            }
            IAudioEndpointVolume_Release(pEndptVol);
        }

        IAudioMeterInformation *pDevMeter = NULL;
        if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioMeterInformation,
                                         CLSCTX_ALL, NULL, (void **)&pDevMeter)) && pDevMeter) {
            float dpk = 0.0f;
            if (SUCCEEDED(IAudioMeterInformation_GetPeakValue(pDevMeter, &dpk))) {
                dev->peak = dpk;
            }
            IAudioMeterInformation_Release(pDevMeter);
        }

        int devIdx = g_app.deviceCount++;
        if (dev->isDefault) defaultDevIdx = devIdx;

        /* Enumerate sessions on this device into rawApps */
        IAudioSessionManager2 *pMgr = NULL;
        if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioSessionManager2,
                                         CLSCTX_ALL, NULL, (void **)&pMgr)) && pMgr) {
            IAudioSessionEnumerator *pEnum = NULL;
            if (SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(pMgr, &pEnum)) && pEnum) {
                int sessCount = 0;
                IAudioSessionEnumerator_GetCount(pEnum, &sessCount);

                for (int s = 0; s < sessCount && rawCount < MAX_APPS; s++) {
                    IAudioSessionControl *pCtrl = NULL;
                    if (FAILED(IAudioSessionEnumerator_GetSession(pEnum, s, &pCtrl)) || !pCtrl)
                        continue;

                    AudioSessionState state = AudioSessionStateExpired;
                    IAudioSessionControl_GetState(pCtrl, &state);
                    if (state == AudioSessionStateExpired) {
                        IAudioSessionControl_Release(pCtrl);
                        continue;
                    }

                    IAudioSessionControl2 *pCtrl2 = NULL;
                    if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                            pCtrl, &IID_IAudioSessionControl2, (void **)&pCtrl2)) && pCtrl2) {
                        BOOL isSystem = (IAudioSessionControl2_IsSystemSoundsSession(pCtrl2) == S_OK);
                        DWORD pid = 0;
                        IAudioSessionControl2_GetProcessId(pCtrl2, &pid);

                        if (!isSystem && pid != 0 && IsProcessAlive(pid)) {
                            int existing = -1;
                            for (int k = 0; k < rawCount; k++) {
                                if (rawApps[k].pid == pid && rawApps[k].deviceIndex == devIdx) {
                                    existing = k;
                                    break;
                                }
                            }

                            float vol = 1.0f;
                            BOOL muted = FALSE;
                            ISimpleAudioVolume *pVol = NULL;
                            if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                    pCtrl, &IID_ISimpleAudioVolume, (void **)&pVol)) && pVol) {
                                ISimpleAudioVolume_GetMasterVolume(pVol, &vol);
                                ISimpleAudioVolume_GetMute(pVol, &muted);
                                ISimpleAudioVolume_Release(pVol);
                            }

                            float peak = 0.0f;
                            IAudioMeterInformation *pMeter = NULL;
                            if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                    pCtrl, &IID_IAudioMeterInformation, (void **)&pMeter)) && pMeter) {
                                IAudioMeterInformation_GetPeakValue(pMeter, &peak);
                                IAudioMeterInformation_Release(pMeter);
                            }

                            if (existing >= 0) {
                                if (peak > rawApps[existing].peak) rawApps[existing].peak = peak;
                                if (state == AudioSessionStateActive) rawApps[existing].active = TRUE;
                            } else {
                                AppSessionInfo *app = &rawApps[rawCount++];
                                ZeroMemory(app, sizeof(*app));
                                app->pid = pid;
                                app->deviceIndex = devIdx;
                                app->volume = vol;
                                app->peak = peak;
                                app->muted = muted;
                                app->active = (state == AudioSessionStateActive);

                                GetProcessDisplayInfo(pid, app->name, 128, app->exePath, MAX_PATH);
                                app->icon = GetCachedAppIcon(app->exePath);
                            }
                        }
                        IAudioSessionControl2_Release(pCtrl2);
                    }
                    IAudioSessionControl_Release(pCtrl);
                }
                IAudioSessionEnumerator_Release(pEnum);
            }
            IAudioSessionManager2_Release(pMgr);
        }

        IMMDevice_Release(pDev);
    }

    IMMDeviceCollection_Release(pCol);

    /*
     * Reconcile sessions so rerouted programs do not leave stale ghosts on old devices:
     *   - WASAPI keeps old IAudioSessionControl instances in AudioSessionStateInactive
     *     on previous endpoints until the process exits.
     *   - Pass 1 (per-PID): if a PID has any Active session, keep only its Active session(s)
     *     (dropping silent leftover handles on non-persisted devices); if all sessions for a
     *     PID are Inactive, emit a single entry placed on its persisted policy endpoint
     *     (or default endpoint when multiple stale Inactive sessions exist).
     *   - Pass 2 (same executable): prune extra Inactive sibling-PID ghosts when the same
     *     executable already has an Active session or primary card.
     */
    AppSessionInfo stage1[MAX_APPS];
    int stage1Count = 0;
    BOOL pidHandled[MAX_APPS] = { 0 };

    for (int i = 0; i < rawCount; i++) {
        if (pidHandled[i]) continue;
        DWORD pid = rawApps[i].pid;

        int totalForPid = 0;
        BOOL hasActive = FALSE;
        for (int j = i; j < rawCount; j++) {
            if (rawApps[j].pid == pid) {
                pidHandled[j] = TRUE;
                totalForPid++;
                if (rawApps[j].active) hasActive = TRUE;
            }
        }

        wchar_t persistedId[256] = { 0 };
        int persistedIdx = -1;
        if (PolicyBridge_GetPersistedDeviceId(pid, g_app.currentFlow, persistedId, 256)) {
            persistedIdx = FindDeviceIndexById(persistedId);
        }

        if (hasActive) {
            BOOL hasActiveOnPersisted = FALSE;
            if (persistedIdx >= 0) {
                for (int j = 0; j < rawCount; j++) {
                    if (rawApps[j].pid == pid && rawApps[j].active && rawApps[j].deviceIndex == persistedIdx) {
                        hasActiveOnPersisted = TRUE;
                        break;
                    }
                }
            }

            for (int j = 0; j < rawCount && stage1Count < MAX_APPS; j++) {
                if (rawApps[j].pid != pid || !rawApps[j].active) continue;
                /* Drop silent unclosed handle on old device if stream is already Active on persisted target */
                if (hasActiveOnPersisted && rawApps[j].deviceIndex != persistedIdx && rawApps[j].peak < 0.0001f) {
                    continue;
                }
                stage1[stage1Count++] = rawApps[j];
            }
        } else {
            /* All sessions for this PID are Inactive (paused / idle) -> emit at most ONE entry */
            int chosenIdx = i;
            int targetDevIdx = rawApps[i].deviceIndex;

            if (persistedIdx >= 0) {
                targetDevIdx = persistedIdx;
                for (int j = 0; j < rawCount; j++) {
                    if (rawApps[j].pid == pid && rawApps[j].deviceIndex == persistedIdx) {
                        chosenIdx = j;
                        break;
                    }
                }
            } else if (totalForPid > 1 && defaultDevIdx >= 0) {
                targetDevIdx = defaultDevIdx;
                for (int j = 0; j < rawCount; j++) {
                    if (rawApps[j].pid == pid && rawApps[j].deviceIndex == defaultDevIdx) {
                        chosenIdx = j;
                        break;
                    }
                }
            }

            if (stage1Count < MAX_APPS) {
                AppSessionInfo merged = rawApps[chosenIdx];
                merged.deviceIndex = targetDevIdx;
                stage1[stage1Count++] = merged;
            }
        }
    }

    /* Pass 2: Prune extra Inactive sibling-PID ghosts for multi-process apps (Discord/Browser/Spotify) */
    for (int i = 0; i < stage1Count && g_app.appCount < MAX_APPS; i++) {
        if (!stage1[i].active && stage1[i].exePath[0] != L'\0') {
            BOOL skipGhost = FALSE;
            for (int j = 0; j < stage1Count; j++) {
                if (j == i || stage1[j].exePath[0] == L'\0') continue;
                if (_wcsicmp(stage1[i].exePath, stage1[j].exePath) != 0) continue;

                if (stage1[j].active) {
                    /* Same executable already has a live Active stream -> hide stale Inactive sibling */
                    skipGhost = TRUE;
                    break;
                }
                if (!stage1[j].active && j < i) {
                    /* Keep only one idle card per executable when all sibling PIDs are Inactive */
                    skipGhost = TRUE;
                    break;
                }
            }
            if (skipGhost) continue;
        }
        g_app.apps[g_app.appCount++] = stage1[i];
    }
}

static void SetDeviceVolumeOrMute(int deviceIdx, float newVol, int toggleMute) {
    if (!g_app.enumerator || deviceIdx < 0 || deviceIdx >= g_app.deviceCount) return;

    IMMDevice *pDev = NULL;
    if (FAILED(IMMDeviceEnumerator_GetDevice(
            g_app.enumerator, g_app.devices[deviceIdx].id, &pDev)) || !pDev) return;

    IAudioEndpointVolume *pEndptVol = NULL;
    if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioEndpointVolume,
                                     CLSCTX_ALL, NULL, (void **)&pEndptVol)) && pEndptVol) {
        if (newVol >= 0.0f) {
            if (newVol > 1.0f) newVol = 1.0f;
            if (SUCCEEDED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(pEndptVol, newVol, NULL))) {
                g_app.devices[deviceIdx].volume = newVol;
            }
        }
        if (toggleMute) {
            BOOL cur = FALSE;
            if (SUCCEEDED(IAudioEndpointVolume_GetMute(pEndptVol, &cur))) {
                if (SUCCEEDED(IAudioEndpointVolume_SetMute(pEndptVol, !cur, NULL))) {
                    g_app.devices[deviceIdx].muted = !cur;
                }
            }
        }
        IAudioEndpointVolume_Release(pEndptVol);
    }
    IMMDevice_Release(pDev);
}

static float ComputeSliderValueFromX(const RECT *sliderRect, int mouseX) {
    int pad = 6;
    int left = sliderRect->left + pad;
    int right = sliderRect->right - pad;
    if (right <= left) return 0.0f;
    float t = (float)(mouseX - left) / (float)(right - left);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t;
}

static void SetAppVolumeOrMute(DWORD targetPid, int deviceIdx, float newVol, int toggleMute, int setMuteVal) {
    if (!g_app.enumerator || deviceIdx < 0 || deviceIdx >= g_app.deviceCount) return;

    IMMDevice *pDev = NULL;
    if (FAILED(IMMDeviceEnumerator_GetDevice(
            g_app.enumerator, g_app.devices[deviceIdx].id, &pDev)) || !pDev) return;

    IAudioSessionManager2 *pMgr = NULL;
    if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioSessionManager2,
                                     CLSCTX_ALL, NULL, (void **)&pMgr)) && pMgr) {
        IAudioSessionEnumerator *pEnum = NULL;
        if (SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(pMgr, &pEnum)) && pEnum) {
            int sessCount = 0;
            IAudioSessionEnumerator_GetCount(pEnum, &sessCount);
            for (int s = 0; s < sessCount; s++) {
                IAudioSessionControl *pCtrl = NULL;
                if (FAILED(IAudioSessionEnumerator_GetSession(pEnum, s, &pCtrl)) || !pCtrl) continue;

                IAudioSessionControl2 *pCtrl2 = NULL;
                if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                        pCtrl, &IID_IAudioSessionControl2, (void **)&pCtrl2)) && pCtrl2) {
                    DWORD pid = 0;
                    IAudioSessionControl2_GetProcessId(pCtrl2, &pid);
                    if (pid == targetPid) {
                        ISimpleAudioVolume *pVol = NULL;
                        if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                pCtrl, &IID_ISimpleAudioVolume, (void **)&pVol)) && pVol) {
                            if (newVol >= 0.0f) {
                                if (newVol > 1.0f) newVol = 1.0f;
                                ISimpleAudioVolume_SetMasterVolume(pVol, newVol, NULL);
                            }
                            if (toggleMute) {
                                BOOL cur = FALSE;
                                ISimpleAudioVolume_GetMute(pVol, &cur);
                                ISimpleAudioVolume_SetMute(pVol, !cur, NULL);
                            } else if (setMuteVal >= 0) {
                                ISimpleAudioVolume_SetMute(pVol, setMuteVal ? TRUE : FALSE, NULL);
                            }
                            ISimpleAudioVolume_Release(pVol);
                        }
                    }
                    IAudioSessionControl2_Release(pCtrl2);
                }
                IAudioSessionControl_Release(pCtrl);
            }
            IAudioSessionEnumerator_Release(pEnum);
        }
        IAudioSessionManager2_Release(pMgr);
    }
    IMMDevice_Release(pDev);
}

/* -------------------------------------------------------------------------- */
/* Spotify + Discord Voice Guard (Prevents 30s Transmit Auto-Pause)           */
/* -------------------------------------------------------------------------- */

typedef struct PidRoleCacheEntry {
    DWORD pid;
    int role; /* 0 = other, 1 = Spotify, 2 = Discord */
} PidRoleCacheEntry;

typedef struct VoiceGuardState {
    BOOL enabled;
    BOOL dipActive;
    BOOL pendingResume;
    BOOL wasSpotifyActive;
    BOOL awaitingAppCommandVerify;

    DWORD dipPid;
    wchar_t dipDeviceId[256];
    float savedDiscordVol;

    ULONGLONG dipEndTick;
    ULONGLONG streakStartTick;
    ULONGLONG quietSinceTick;
    ULONGLONG syntheticKeyTick;
    ULONGLONG lastUserMediaKeyTick;
    ULONGLONG lastAutoResumeTick;
    ULONGLONG appCommandSentTick;

    int pulseCount;
    int resumeCount;

    /* Saved Windows communications ducking preference */
    BOOL duckingSaved;
    BOOL duckingExisted;
    DWORD savedDuckingVal;

    PidRoleCacheEntry pidCache[128];
    int pidCacheCount;
    int pidCacheCursor;
} VoiceGuardState;

static VoiceGuardState g_guard = { 0 };

static int ClassifyPidRole(DWORD pid) {
    if (pid == 0) return 0;

    for (int i = 0; i < g_guard.pidCacheCount; i++) {
        if (g_guard.pidCache[i].pid == pid) {
            return g_guard.pidCache[i].role;
        }
    }

    wchar_t name[128] = { 0 };
    wchar_t exe[MAX_PATH] = { 0 };
    GetProcessDisplayInfo(pid, name, 128, exe, MAX_PATH);

    int role = 0;
    if (_wcsicmp(name, L"Spotify") == 0) {
        role = 1;
    } else if (_wcsicmp(name, L"Discord") == 0) {
        role = 2;
    }

    int idx = g_guard.pidCacheCursor;
    g_guard.pidCache[idx].pid = pid;
    g_guard.pidCache[idx].role = role;
    g_guard.pidCacheCursor = (idx + 1) % 128;
    if (g_guard.pidCacheCount < 128) g_guard.pidCacheCount++;

    return role;
}

static void SetSessionVolumeByDeviceId(const wchar_t *deviceId, DWORD targetPid, float vol) {
    if (!g_app.enumerator || !deviceId || deviceId[0] == L'\0' || targetPid == 0) return;

    IMMDevice *pDev = NULL;
    if (FAILED(IMMDeviceEnumerator_GetDevice(g_app.enumerator, deviceId, &pDev)) || !pDev)
        return;

    IAudioSessionManager2 *pMgr = NULL;
    if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioSessionManager2,
                                     CLSCTX_ALL, NULL, (void **)&pMgr)) && pMgr) {
        IAudioSessionEnumerator *pEnum = NULL;
        if (SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(pMgr, &pEnum)) && pEnum) {
            int count = 0;
            IAudioSessionEnumerator_GetCount(pEnum, &count);
            for (int i = 0; i < count; i++) {
                IAudioSessionControl *pCtrl = NULL;
                if (FAILED(IAudioSessionEnumerator_GetSession(pEnum, i, &pCtrl)) || !pCtrl)
                    continue;

                IAudioSessionControl2 *pCtrl2 = NULL;
                if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                        pCtrl, &IID_IAudioSessionControl2, (void **)&pCtrl2)) && pCtrl2) {
                    DWORD pid = 0;
                    IAudioSessionControl2_GetProcessId(pCtrl2, &pid);
                    if (pid == targetPid) {
                        ISimpleAudioVolume *pVol = NULL;
                        if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                pCtrl, &IID_ISimpleAudioVolume, (void **)&pVol)) && pVol) {
                            if (vol < 0.0f) vol = 0.0f;
                            if (vol > 1.0f) vol = 1.0f;
                            ISimpleAudioVolume_SetMasterVolume(pVol, vol, NULL);
                            ISimpleAudioVolume_Release(pVol);
                        }
                    }
                    IAudioSessionControl2_Release(pCtrl2);
                }
                IAudioSessionControl_Release(pCtrl);
            }
            IAudioSessionEnumerator_Release(pEnum);
        }
        IAudioSessionManager2_Release(pMgr);
    }
    IMMDevice_Release(pDev);
}

static BOOL CALLBACK FindSpotifyHwndEnumProc(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0 && ClassifyPidRole(pid) == 1) {
        wchar_t cls[128] = { 0 };
        GetClassNameW(hwnd, cls, 127);
        if (wcsncmp(cls, L"Chrome_WidgetWin", 16) == 0) {
            *(HWND *)lParam = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL VoiceGuard_IsSpotifyForeground(void) {
    HWND fg = GetForegroundWindow();
    if (!fg) return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return (pid != 0 && ClassifyPidRole(pid) == 1);
}

static void VoiceGuard_SendSpotifyPlay(ULONGLONG now) {
    g_guard.lastAutoResumeTick = now;

    HWND spotifyHwnd = NULL;
    EnumWindows(FindSpotifyHwndEnumProc, (LPARAM)&spotifyHwnd);
    if (spotifyHwnd) {
        /* APPCOMMAND_MEDIA_PLAY (46) explicitly plays rather than toggling pause */
        LPARAM cmd = MAKELPARAM(0, 46 /* APPCOMMAND_MEDIA_PLAY */);
        SendMessageW(spotifyHwnd, 0x0319 /* WM_APPCOMMAND */, (WPARAM)spotifyHwnd, cmd);
        g_guard.awaitingAppCommandVerify = TRUE;
        g_guard.appCommandSentTick = now;
        return;
    }

    /* Fallback when MSIX Spotify is minimized to tray with no top-level HWND */
    g_guard.syntheticKeyTick = now;
    keybd_event(VK_MEDIA_PLAY_PAUSE, 0, 0, 0);
    keybd_event(VK_MEDIA_PLAY_PAUSE, 0, KEYEVENTF_KEYUP, 0);
}

static void VoiceGuard_ApplyDuckingOff(void) {
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Multimedia\\Audio",
                        0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        if (!g_guard.duckingSaved) {
            DWORD val = 0;
            DWORD cb = sizeof(val);
            DWORD type = 0;
            if (RegQueryValueExW(hKey, L"UserDuckingPreference", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
                type == REG_DWORD) {
                g_guard.duckingExisted = TRUE;
                g_guard.savedDuckingVal = val;
            } else {
                g_guard.duckingExisted = FALSE;
                g_guard.savedDuckingVal = 3;
            }
            g_guard.duckingSaved = TRUE;
        }
        DWORD doNothing = 3;
        RegSetValueExW(hKey, L"UserDuckingPreference", 0, REG_DWORD, (const BYTE *)&doNothing, sizeof(doNothing));
        RegCloseKey(hKey);
    }
}

static void VoiceGuard_RestoreDucking(void) {
    if (!g_guard.duckingSaved) return;
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Multimedia\\Audio",
                      0, KEY_WRITE, &hKey) == ERROR_SUCCESS) {
        if (g_guard.duckingExisted) {
            RegSetValueExW(hKey, L"UserDuckingPreference", 0, REG_DWORD,
                           (const BYTE *)&g_guard.savedDuckingVal, sizeof(g_guard.savedDuckingVal));
        } else {
            RegDeleteValueW(hKey, L"UserDuckingPreference");
        }
        RegCloseKey(hKey);
    }
    g_guard.duckingSaved = FALSE;
}

static void VoiceGuard_ForceRestoreDip(void) {
    if (g_guard.dipActive) {
        SetSessionVolumeByDeviceId(g_guard.dipDeviceId, g_guard.dipPid, g_guard.savedDiscordVol);
        g_guard.dipActive = FALSE;
        g_guard.pendingResume = FALSE;
    }
    g_guard.streakStartTick = 0;
    g_guard.quietSinceTick = 0;
}

static void VoiceGuard_SetEnabled(BOOL enable) {
    if (g_guard.enabled == enable) return;
    g_guard.enabled = enable;
    if (enable) {
        VoiceGuard_ApplyDuckingOff();
        wcscpy(g_app.statusText,
               L"Spotify Guard ON \x2014 preventing Discord 30s voice-transmit auto-pause while connected to voice chat");
    } else {
        VoiceGuard_ForceRestoreDip();
        VoiceGuard_RestoreDucking();
        wcscpy(g_app.statusText, L"Spotify Guard OFF \x2014 restored default behavior");
    }
}

static void VoiceGuard_ScanRoleSessions(
    EDataFlow flow,
    int targetRole,
    BOOL *outAnyActive,
    BOOL *outMuted,
    float *outVol,
    float *outPeak,
    DWORD *outPid,
    wchar_t *outDevId,
    size_t devIdCap)
{
    *outAnyActive = FALSE;
    if (outMuted) *outMuted = FALSE;
    if (outVol) *outVol = 1.0f;
    if (outPeak) *outPeak = 0.0f;
    if (outPid) *outPid = 0;
    if (outDevId && devIdCap > 0) outDevId[0] = L'\0';

    if (!g_app.enumerator) return;

    IMMDeviceCollection *pCol = NULL;
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(
            g_app.enumerator, flow, DEVICE_STATE_ACTIVE, &pCol)) || !pCol)
        return;

    UINT devCount = 0;
    IMMDeviceCollection_GetCount(pCol, &devCount);

    for (UINT d = 0; d < devCount; d++) {
        IMMDevice *pDev = NULL;
        if (FAILED(IMMDeviceCollection_Item(pCol, d, &pDev)) || !pDev) continue;

        IAudioSessionManager2 *pMgr = NULL;
        if (SUCCEEDED(IMMDevice_Activate(pDev, &IID_IAudioSessionManager2,
                                         CLSCTX_ALL, NULL, (void **)&pMgr)) && pMgr) {
            IAudioSessionEnumerator *pEnum = NULL;
            if (SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(pMgr, &pEnum)) && pEnum) {
                int sessCount = 0;
                IAudioSessionEnumerator_GetCount(pEnum, &sessCount);

                for (int s = 0; s < sessCount; s++) {
                    IAudioSessionControl *pCtrl = NULL;
                    if (FAILED(IAudioSessionEnumerator_GetSession(pEnum, s, &pCtrl)) || !pCtrl)
                        continue;

                    AudioSessionState st = AudioSessionStateExpired;
                    IAudioSessionControl_GetState(pCtrl, &st);
                    if (st == AudioSessionStateActive) {
                        IAudioSessionControl2 *pCtrl2 = NULL;
                        if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                pCtrl, &IID_IAudioSessionControl2, (void **)&pCtrl2)) && pCtrl2) {
                            DWORD pid = 0;
                            IAudioSessionControl2_GetProcessId(pCtrl2, &pid);
                            if (pid != 0 && ClassifyPidRole(pid) == targetRole) {
                                *outAnyActive = TRUE;
                                if (outPid) *outPid = pid;

                                if (outDevId && devIdCap > 0 && outDevId[0] == L'\0') {
                                    LPWSTR idStr = NULL;
                                    if (SUCCEEDED(IMMDevice_GetId(pDev, &idStr)) && idStr) {
                                        wcsncpy(outDevId, idStr, devIdCap - 1);
                                        outDevId[devIdCap - 1] = L'\0';
                                        CoTaskMemFree(idStr);
                                    }
                                }

                                if (outVol || outMuted) {
                                    ISimpleAudioVolume *pVol = NULL;
                                    if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                            pCtrl, &IID_ISimpleAudioVolume, (void **)&pVol)) && pVol) {
                                        float v = 1.0f;
                                        BOOL m = FALSE;
                                        ISimpleAudioVolume_GetMasterVolume(pVol, &v);
                                        ISimpleAudioVolume_GetMute(pVol, &m);
                                        if (outVol) *outVol = v;
                                        if (outMuted) *outMuted = m;
                                        ISimpleAudioVolume_Release(pVol);
                                    }
                                }

                                if (outPeak) {
                                    IAudioMeterInformation *pMeter = NULL;
                                    if (SUCCEEDED(IAudioSessionControl_QueryInterface(
                                            pCtrl, &IID_IAudioMeterInformation, (void **)&pMeter)) && pMeter) {
                                        float pk = 0.0f;
                                        IAudioMeterInformation_GetPeakValue(pMeter, &pk);
                                        if (pk > *outPeak) *outPeak = pk;
                                        IAudioMeterInformation_Release(pMeter);
                                    }
                                }
                            }
                            IAudioSessionControl2_Release(pCtrl2);
                        }
                    }
                    IAudioSessionControl_Release(pCtrl);
                }
                IAudioSessionEnumerator_Release(pEnum);
            }
            IAudioSessionManager2_Release(pMgr);
        }
        IMMDevice_Release(pDev);
    }
    IMMDeviceCollection_Release(pCol);
}

static void VoiceGuard_Tick(HWND hwnd) {
    ULONGLONG now = GetTickCount64();

    /* 1. Observe manual hardware media-key presses by user */
    if ((now - g_guard.syntheticKeyTick) > 700ULL) {
        if ((GetAsyncKeyState(VK_MEDIA_PLAY_PAUSE) & 0x8001) != 0 ||
            (GetAsyncKeyState(VK_MEDIA_STOP) & 0x8001) != 0) {
            g_guard.lastUserMediaKeyTick = now;
        }
    }

    /* 2. Complete active 500ms Discord capture volume micro-dip if finished */
    if (g_guard.dipActive && now >= g_guard.dipEndTick) {
        SetSessionVolumeByDeviceId(g_guard.dipDeviceId, g_guard.dipPid, g_guard.savedDiscordVol);
        g_guard.dipActive = FALSE;
        g_guard.streakStartTick = 0;
        g_guard.quietSinceTick = 0;

        if (g_guard.pendingResume) {
            g_guard.pendingResume = FALSE;
            VoiceGuard_SendSpotifyPlay(now);
        }
        InvalidateRect(hwnd, NULL, FALSE);
    }

    if (!g_guard.enabled) return;

    /* 3. Inspect live Spotify (Render) and Discord (Capture) sessions */
    BOOL spotifyActive = FALSE;
    float spotifyPeak = 0.0f;
    VoiceGuard_ScanRoleSessions(eRender, 1 /* Spotify */,
                                &spotifyActive, NULL, NULL, &spotifyPeak, NULL, NULL, 0);

    /* Fallback key verification if WM_APPCOMMAND didn't wake tray-hidden MSIX Spotify */
    if (g_guard.awaitingAppCommandVerify && (now - g_guard.appCommandSentTick) >= 400ULL) {
        g_guard.awaitingAppCommandVerify = FALSE;
        if (!spotifyActive) {
            g_guard.syntheticKeyTick = now;
            keybd_event(VK_MEDIA_PLAY_PAUSE, 0, 0, 0);
            keybd_event(VK_MEDIA_PLAY_PAUSE, 0, KEYEVENTF_KEYUP, 0);
        }
    }

    BOOL discordCapActive = FALSE;
    BOOL discordCapMuted = FALSE;
    float discordCapVol = 1.0f;
    float discordCapPeak = 0.0f;
    DWORD discordCapPid = 0;
    wchar_t discordCapDevId[256] = { 0 };
    VoiceGuard_ScanRoleSessions(eCapture, 2 /* Discord */,
                                &discordCapActive, &discordCapMuted, &discordCapVol,
                                &discordCapPeak, &discordCapPid, discordCapDevId, 256);

    /* 4. Layer 1: Proactive 30-second voice-transmit streak reset */
    if (!g_guard.dipActive) {
        if (spotifyActive && discordCapActive && !discordCapMuted && discordCapVol > 0.02f) {
            if (discordCapPeak > 0.0005f) {
                g_guard.quietSinceTick = 0;
                if (g_guard.streakStartTick == 0) {
                    g_guard.streakStartTick = now;
                }
            } else {
                if (g_guard.quietSinceTick == 0) {
                    g_guard.quietSinceTick = now;
                } else if ((now - g_guard.quietSinceTick) >= GUARD_QUIET_RESET_MS) {
                    g_guard.streakStartTick = 0;
                }
            }

            if (g_guard.streakStartTick != 0) {
                ULONGLONG streakMs = now - g_guard.streakStartTick;
                BOOL softWindow = (streakMs >= GUARD_SOFT_STREAK_MS && discordCapPeak < 0.055f);
                BOOL hardWindow = (streakMs >= GUARD_HARD_STREAK_MS);

                if (softWindow || hardWindow) {
                    g_guard.savedDiscordVol = discordCapVol;
                    g_guard.dipPid = discordCapPid;
                    wcsncpy(g_guard.dipDeviceId, discordCapDevId, 255);
                    g_guard.dipDeviceId[255] = L'\0';

                    SetSessionVolumeByDeviceId(discordCapDevId, discordCapPid, 0.0f);
                    g_guard.dipActive = TRUE;
                    g_guard.dipEndTick = now + GUARD_DIP_MS;
                    g_guard.pulseCount++;

                    _snwprintf(g_app.statusText, 256,
                               L"Spotify Guard: reset Discord 30s transmit timer at %.1fs (gate #%d) \x2014 Spotify uninterrupted",
                               (double)streakMs / 1000.0, g_guard.pulseCount);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
        } else {
            g_guard.streakStartTick = 0;
            g_guard.quietSinceTick = 0;
        }
    }

    /* 5. Layer 2: Instant auto-resume fallback if Discord still paused Spotify in background */
    if (g_guard.wasSpotifyActive && !spotifyActive && discordCapActive) {
        BOOL recentUserKey = ((now - g_guard.lastUserMediaKeyTick) < 2500ULL);
        BOOL spotifyFg = VoiceGuard_IsSpotifyForeground();
        BOOL cooldownOk = ((now - g_guard.lastAutoResumeTick) > 5000ULL);

        if (!recentUserKey && !spotifyFg && cooldownOk) {
            g_guard.resumeCount++;
            if (!g_guard.dipActive && !discordCapMuted && discordCapVol > 0.02f && discordCapPid != 0) {
                g_guard.savedDiscordVol = discordCapVol;
                g_guard.dipPid = discordCapPid;
                wcsncpy(g_guard.dipDeviceId, discordCapDevId, 255);
                g_guard.dipDeviceId[255] = L'\0';

                SetSessionVolumeByDeviceId(discordCapDevId, discordCapPid, 0.0f);
                g_guard.dipActive = TRUE;
                g_guard.dipEndTick = now + GUARD_DIP_MS;
                g_guard.pendingResume = TRUE;
            } else {
                VoiceGuard_SendSpotifyPlay(now);
            }

            _snwprintf(g_app.statusText, 256,
                       L"Spotify Guard: intercepted Discord auto-pause (#%d) \x2014 resuming Spotify playback",
                       g_guard.resumeCount);
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }

    g_guard.wasSpotifyActive = spotifyActive;
}

static void VoiceGuard_Shutdown(void) {
    VoiceGuard_ForceRestoreDip();
    VoiceGuard_RestoreDucking();
}

/* -------------------------------------------------------------------------- */
/* Layout & Hit Testing                                                       */
/* -------------------------------------------------------------------------- */

static void ComputeLayout(int clientW, int clientH) {
    /* Topbar buttons */
    int bx = 190;
    int by = 12;
    int bh = 32;
    SetRect(&g_app.btnOutputs,  bx,        by, bx + 88,  by + bh);
    SetRect(&g_app.btnInputs,   bx + 94,   by, bx + 176, by + bh);
    SetRect(&g_app.btnGuard,    bx + 186,  by, bx + 354, by + bh);
    SetRect(&g_app.btnRefresh,  clientW - 210, by, clientW - 122, by + bh);
    SetRect(&g_app.btnResetAll, clientW - 114, by, clientW - 16,  by + bh);

    if (g_app.deviceCount == 0) {
        g_app.maxScrollX = 0;
        g_app.scrollX = 0;
        return;
    }

    int availW = clientW - 2 * BAY_PAD;
    int bayW = (availW - (g_app.deviceCount - 1) * BAY_GAP) / g_app.deviceCount;
    if (bayW < BAY_MIN_W) bayW = BAY_MIN_W;
    if (bayW > BAY_MAX_W) bayW = BAY_MAX_W;

    int totalW = g_app.deviceCount * bayW + (g_app.deviceCount - 1) * BAY_GAP + 2 * BAY_PAD;
    g_app.maxScrollX = (totalW > clientW) ? (totalW - clientW) : 0;
    if (g_app.scrollX > g_app.maxScrollX) g_app.scrollX = g_app.maxScrollX;
    if (g_app.scrollX < 0) g_app.scrollX = 0;

    int bayTop = TOPBAR_H + BAY_PAD;
    int bayBottom = clientH - STATUSBAR_H - BAY_PAD;
    if (bayBottom < bayTop + 120) bayBottom = bayTop + 120;

    int yOffsets[MAX_DEVICES];
    for (int d = 0; d < g_app.deviceCount; d++) {
        int x = BAY_PAD + d * (bayW + BAY_GAP) - g_app.scrollX;
        SetRect(&g_app.devices[d].bayRect, x, bayTop, x + bayW, bayBottom);
        SetRect(&g_app.devices[d].muteRect,
                x + 12, bayTop + 53, x + 56, bayTop + 73);
        SetRect(&g_app.devices[d].sliderRect,
                x + 62, bayTop + 53, x + bayW - 12, bayTop + 73);
        yOffsets[d] = bayTop + BAY_HEADER_H + 10;
    }

    for (int a = 0; a < g_app.appCount; a++) {
        int d = g_app.apps[a].deviceIndex;
        if (d < 0 || d >= g_app.deviceCount) continue;
        RECT *br = &g_app.devices[d].bayRect;
        SetRect(&g_app.apps[a].cardRect,
                br->left + 10,
                yOffsets[d],
                br->right - 10,
                yOffsets[d] + APP_CARD_H);
        yOffsets[d] += APP_CARD_H + APP_CARD_GAP;
    }
}

static int HitTestApp(POINT pt) {
    for (int i = 0; i < g_app.appCount; i++) {
        if (PtInRect(&g_app.apps[i].cardRect, pt)) return i;
    }
    return -1;
}

static int HitTestDevice(POINT pt) {
    for (int d = 0; d < g_app.deviceCount; d++) {
        if (PtInRect(&g_app.devices[d].bayRect, pt)) return d;
    }
    return -1;
}

static int HitTestDeviceSlider(POINT pt) {
    for (int d = 0; d < g_app.deviceCount; d++) {
        if (g_app.devices[d].hasVolume && PtInRect(&g_app.devices[d].sliderRect, pt)) return d;
    }
    return -1;
}

static int HitTestDeviceMute(POINT pt) {
    for (int d = 0; d < g_app.deviceCount; d++) {
        if (g_app.devices[d].hasVolume && PtInRect(&g_app.devices[d].muteRect, pt)) return d;
    }
    return -1;
}

static int HitTestDeviceHeader(POINT pt) {
    for (int d = 0; d < g_app.deviceCount; d++) {
        RECT hdr = {
            g_app.devices[d].bayRect.left,
            g_app.devices[d].bayRect.top,
            g_app.devices[d].bayRect.right,
            g_app.devices[d].bayRect.top + BAY_HEADER_H
        };
        if (PtInRect(&hdr, pt)) return d;
    }
    return -1;
}

static int HitTestTopButton(POINT pt) {
    if (PtInRect(&g_app.btnOutputs, pt))  return 1;
    if (PtInRect(&g_app.btnInputs, pt))   return 2;
    if (PtInRect(&g_app.btnRefresh, pt))  return 3;
    if (PtInRect(&g_app.btnResetAll, pt)) return 4;
    if (PtInRect(&g_app.btnGuard, pt))    return 5;
    return 0;
}

/* -------------------------------------------------------------------------- */
/* GDI Drawing Helpers                                                        */
/* -------------------------------------------------------------------------- */

static void FillRoundRect(HDC hdc, RECT r, int radius, COLORREF fill, COLORREF border, int borderW) {
    HBRUSH hbr = CreateSolidBrush(fill);
    HPEN hpen = CreatePen(PS_SOLID, borderW, border);
    HGDIOBJ oldBr = SelectObject(hdc, hbr);
    HGDIOBJ oldPen = SelectObject(hdc, hpen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(hbr);
    DeleteObject(hpen);
}

static void DrawButton(HDC hdc, RECT r, const wchar_t *label, BOOL active, BOOL hover) {
    COLORREF bg = active ? COL_BTN_ACTIVE : (hover ? COL_BTN_HOVER : COL_BTN_BG);
    COLORREF bd = active ? COL_ACCENT : COL_BAY_BORDER;
    FillRoundRect(hdc, r, 8, bg, bd, 1);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COL_TEXT_PRIMARY);
    SelectObject(hdc, g_app.fontBody);
    DrawTextW(hdc, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void DrawAppCard(HDC hdc, const AppSessionInfo *app, RECT r, BOOL hovered, BOOL ghost) {
    COLORREF bg = ghost ? RGB(36, 40, 49) : (hovered ? COL_CARD_HOVER : COL_CARD_BG);
    COLORREF bd = app->muted ? COL_RED : (hovered ? COL_ACCENT : COL_CARD_BORDER);
    FillRoundRect(hdc, r, 10, bg, bd, hovered ? 2 : 1);

    /* App Icon */
    int iconX = r.left + 10;
    int iconY = r.top + (APP_CARD_H - APP_ICON_SIZE) / 2 - 4;
    if (app->icon) {
        DrawIconEx(hdc, iconX, iconY, app->icon, APP_ICON_SIZE, APP_ICON_SIZE, 0, NULL, DI_NORMAL);
    } else {
        RECT ir = { iconX, iconY, iconX + APP_ICON_SIZE, iconY + APP_ICON_SIZE };
        FillRoundRect(hdc, ir, 6, COL_ACCENT_DARK, COL_ACCENT, 1);
    }

    /* App Name */
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ghost ? COL_TEXT_MUTED : COL_TEXT_PRIMARY);
    SelectObject(hdc, g_app.fontBody);
    RECT nameR = { r.left + 50, r.top + 8, r.right - 56, r.top + 28 };
    DrawTextW(hdc, app->name, -1, &nameR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    /* Volume % or MUTED */
    wchar_t volTxt[32];
    if (app->muted) {
        wcscpy(volTxt, L"MUTED");
        SetTextColor(hdc, COL_RED);
    } else {
        _snwprintf(volTxt, 32, L"%d%%", (int)(app->volume * 100.0f + 0.5f));
        SetTextColor(hdc, COL_TEXT_MUTED);
    }
    SelectObject(hdc, g_app.fontSmall);
    RECT volR = { r.right - 54, r.top + 8, r.right - 10, r.top + 28 };
    DrawTextW(hdc, volTxt, -1, &volR, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    /* Volume bar track */
    RECT track = { r.left + 50, r.top + 34, r.right - 12, r.top + 42 };
    FillRoundRect(hdc, track, 4, RGB(26, 29, 36), RGB(26, 29, 36), 1);

    int trackW = track.right - track.left;
    int fillW = (int)(trackW * app->volume);
    if (fillW > 2) {
        RECT fillR = { track.left, track.top, track.left + fillW, track.bottom };
        FillRoundRect(hdc, fillR, 4, app->muted ? COL_RED : COL_ACCENT, app->muted ? COL_RED : COL_ACCENT, 1);
    }

    /* Live Peak Meter bar */
    RECT meterTrack = { r.left + 50, r.top + 47, r.right - 12, r.top + 53 };
    FillRoundRect(hdc, meterTrack, 3, RGB(24, 27, 33), RGB(24, 27, 33), 1);
    int peakW = (int)(trackW * app->peak);
    if (peakW > 2 && !app->muted) {
        COLORREF pCol = (app->peak > 0.85f) ? COL_AMBER : COL_GREEN;
        RECT peakR = { meterTrack.left, meterTrack.top, meterTrack.left + peakW, meterTrack.bottom };
        FillRoundRect(hdc, peakR, 3, pCol, pCol, 1);
    }
}

static void DrawPatchCable(HDC hdc, POINT p0, POINT p3) {
    int dx = abs(p3.x - p0.x) / 2;
    if (dx < 60) dx = 60;
    POINT pts[4] = {
        p0,
        { p0.x + dx, p0.y + 30 },
        { p3.x - dx, p3.y + 30 },
        p3
    };

    /* Outer glow */
    HPEN glowPen = CreatePen(PS_SOLID, 7, COL_ACCENT_DARK);
    HGDIOBJ oldPen = SelectObject(hdc, glowPen);
    PolyBezier(hdc, pts, 4);
    SelectObject(hdc, oldPen);
    DeleteObject(glowPen);

    /* Core cable */
    HPEN corePen = CreatePen(PS_SOLID, 3, COL_ACCENT);
    oldPen = SelectObject(hdc, corePen);
    PolyBezier(hdc, pts, 4);
    SelectObject(hdc, oldPen);
    DeleteObject(corePen);

    /* Plug endpoints */
    HBRUSH plugBr = CreateSolidBrush(COL_ACCENT);
    HGDIOBJ oldBr = SelectObject(hdc, plugBr);
    Ellipse(hdc, p0.x - 5, p0.y - 5, p0.x + 5, p0.y + 5);
    Ellipse(hdc, p3.x - 5, p3.y - 5, p3.x + 5, p3.y + 5);
    SelectObject(hdc, oldBr);
    DeleteObject(plugBr);
}

static void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcWin = BeginPaint(hwnd, &ps);

    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }

    ComputeLayout(w, h);

    /* Double-buffered offscreen DC */
    HDC hdc = CreateCompatibleDC(hdcWin);
    HBITMAP hbm = CreateCompatibleBitmap(hdcWin, w, h);
    HGDIOBJ oldBm = SelectObject(hdc, hbm);

    /* Background */
    HBRUSH bgBr = CreateSolidBrush(COL_BG);
    FillRect(hdc, &rc, bgBr);
    DeleteObject(bgBr);

    /* Top Bar */
    RECT topR = { 0, 0, w, TOPBAR_H };
    HBRUSH topBr = CreateSolidBrush(COL_TOPBAR);
    FillRect(hdc, &topR, topBr);
    DeleteObject(topBr);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COL_TEXT_PRIMARY);
    SelectObject(hdc, g_app.fontTitle);
    RECT titleR = { 18, 0, 210, TOPBAR_H };
    DrawTextW(hdc, L"SignalPirate", -1, &titleR, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    DrawButton(hdc, g_app.btnOutputs,  L"Outputs",   g_app.currentFlow == eRender,  g_app.hoverBtn == 1);
    DrawButton(hdc, g_app.btnInputs,   L"Inputs",    g_app.currentFlow == eCapture, g_app.hoverBtn == 2);
    {
        COLORREF gBg = g_guard.enabled
            ? COL_BTN_GUARD_ON
            : (g_app.hoverBtn == 5 ? COL_BTN_HOVER : COL_BTN_BG);
        COLORREF gBd = g_guard.enabled ? COL_GREEN : COL_BAY_BORDER;
        FillRoundRect(hdc, g_app.btnGuard, 8, gBg, gBd, 1);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, COL_TEXT_PRIMARY);
        SelectObject(hdc, g_app.fontBody);
        DrawTextW(hdc, g_guard.enabled ? L"Spotify Guard: ON" : L"Spotify Guard: OFF",
                  -1, &g_app.btnGuard, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    DrawButton(hdc, g_app.btnRefresh,  L"Refresh",   FALSE,                         g_app.hoverBtn == 3);
    DrawButton(hdc, g_app.btnResetAll, L"Reset All", FALSE,                         g_app.hoverBtn == 4);

    /* Device Bays */
    for (int d = 0; d < g_app.deviceCount; d++) {
        AudioDeviceInfo *dev = &g_app.devices[d];
        BOOL isDropTarget = (g_app.isDragging && g_app.dropTargetDevice == d &&
                             g_app.draggingApp >= 0 &&
                             g_app.apps[g_app.draggingApp].deviceIndex != d);

        COLORREF bayBg = isDropTarget ? COL_BAY_DROP_BG : COL_BAY_BG;
        COLORREF bayBd = isDropTarget ? COL_BAY_DROP_BORDER : COL_BAY_BORDER;
        FillRoundRect(hdc, dev->bayRect, 12, bayBg, bayBd, isDropTarget ? 2 : 1);

        /* Bay Header */
        RECT hdrR = { dev->bayRect.left + 1, dev->bayRect.top + 1,
                      dev->bayRect.right - 1, dev->bayRect.top + BAY_HEADER_H };
        FillRoundRect(hdc, hdrR, 10, COL_BAY_HEADER, COL_BAY_HEADER, 1);

        /* Device Name */
        SetTextColor(hdc, COL_TEXT_PRIMARY);
        SelectObject(hdc, g_app.fontHeader);
        RECT dnR = { hdrR.left + 12, hdrR.top + 8, hdrR.right - 12, hdrR.top + 30 };
        DrawTextW(hdc, dev->name, -1, &dnR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        /* Subtitle: Default badge + app count (left), Volume % (right) */
        int devApps = 0;
        for (int a = 0; a < g_app.appCount; a++) {
            if (g_app.apps[a].deviceIndex == d) devApps++;
        }
        wchar_t sub[64];
        if (dev->isDefault) {
            _snwprintf(sub, 64, L"DEFAULT  \x2022  %d app%s", devApps, devApps == 1 ? L"" : L"s");
            SetTextColor(hdc, COL_ACCENT);
        } else {
            _snwprintf(sub, 64, L"%d app%s", devApps, devApps == 1 ? L"" : L"s");
            SetTextColor(hdc, COL_TEXT_MUTED);
        }
        SelectObject(hdc, g_app.fontSmall);
        RECT subR = { hdrR.left + 12, hdrR.top + 30, hdrR.right - 56, hdrR.top + 47 };
        DrawTextW(hdc, sub, -1, &subR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if (dev->hasVolume) {
            wchar_t dVolTxt[32];
            if (dev->muted) {
                wcscpy(dVolTxt, L"MUTED");
                SetTextColor(hdc, COL_RED);
            } else {
                _snwprintf(dVolTxt, 32, L"%d%%", (int)(dev->volume * 100.0f + 0.5f));
                SetTextColor(hdc, COL_TEXT_PRIMARY);
            }
            RECT dvR = { hdrR.right - 54, hdrR.top + 30, hdrR.right - 12, hdrR.top + 47 };
            DrawTextW(hdc, dVolTxt, -1, &dvR, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

            /* Mute toggle pill */
            BOOL muteHov = (g_app.hoverDeviceMute == d);
            COLORREF mBg = dev->muted ? RGB(92, 34, 38) : (muteHov ? COL_BTN_HOVER : COL_BTN_BG);
            COLORREF mBd = dev->muted ? COL_RED : (muteHov ? COL_ACCENT : COL_CARD_BORDER);
            FillRoundRect(hdc, dev->muteRect, 6, mBg, mBd, 1);
            SetTextColor(hdc, dev->muted ? COL_RED : COL_TEXT_MUTED);
            DrawTextW(hdc, dev->muted ? L"MUTE" : L"VOL", -1, &dev->muteRect,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);

            /* Interactive Device Master Volume Slider */
            int pad = 6;
            int trkLeft = dev->sliderRect.left + pad;
            int trkRight = dev->sliderRect.right - pad;
            int trkCy = (dev->sliderRect.top + dev->sliderRect.bottom) / 2;
            RECT trkR = { trkLeft, trkCy - 3, trkRight, trkCy + 3 };
            FillRoundRect(hdc, trkR, 3, RGB(22, 25, 31), RGB(22, 25, 31), 1);

            int trkW = trkRight - trkLeft;
            int thumbX = trkLeft + (int)(trkW * dev->volume + 0.5f);
            COLORREF fillCol = dev->muted ? COL_RED : COL_ACCENT;
            if (thumbX > trkLeft + 2) {
                RECT fillR = { trkLeft, trkCy - 3, thumbX, trkCy + 3 };
                FillRoundRect(hdc, fillR, 3, fillCol, fillCol, 1);
            }

            /* Circular slider thumb knob */
            BOOL slActive = (g_app.draggingDeviceSlider == d || g_app.hoverDeviceSlider == d);
            int rad = slActive ? 7 : 5;
            HBRUSH thBr = CreateSolidBrush(COL_TEXT_PRIMARY);
            HPEN thPen = CreatePen(PS_SOLID, 2, fillCol);
            HGDIOBJ oldBr = SelectObject(hdc, thBr);
            HGDIOBJ oldPen = SelectObject(hdc, thPen);
            Ellipse(hdc, thumbX - rad, trkCy - rad, thumbX + rad, trkCy + rad);
            SelectObject(hdc, oldBr);
            SelectObject(hdc, oldPen);
            DeleteObject(thBr);
            DeleteObject(thPen);

            /* Subtle live master device peak meter underneath slider */
            RECT pkTrk = { trkLeft, dev->sliderRect.bottom + 4, trkRight, dev->sliderRect.bottom + 7 };
            FillRoundRect(hdc, pkTrk, 2, RGB(24, 27, 33), RGB(24, 27, 33), 1);
            int pkW = (int)(trkW * dev->peak);
            if (pkW > 2 && !dev->muted) {
                COLORREF pkCol = (dev->peak > 0.85f) ? COL_AMBER : COL_GREEN;
                RECT pkFill = { trkLeft, pkTrk.top, trkLeft + pkW, pkTrk.bottom };
                FillRoundRect(hdc, pkFill, 2, pkCol, pkCol, 1);
            }
        }

        /* Empty hint */
        if (devApps == 0) {
            SetTextColor(hdc, COL_TEXT_MUTED);
            SelectObject(hdc, g_app.fontSmall);
            RECT emptyR = { dev->bayRect.left + 14, dev->bayRect.top + BAY_HEADER_H + 24,
                            dev->bayRect.right - 14, dev->bayRect.top + BAY_HEADER_H + 64 };
            DrawTextW(hdc, isDropTarget ? L"Release to patch here" : L"Drop an app block here",
                      -1, &emptyR, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    /* App Cards */
    for (int a = 0; a < g_app.appCount; a++) {
        BOOL isDragged = (g_app.isDragging && g_app.draggingApp == a);
        DrawAppCard(hdc, &g_app.apps[a], g_app.apps[a].cardRect,
                    (!g_app.isDragging && g_app.hoverApp == a), isDragged);
    }

    /* Active Drag: Patch Cable + Floating App Block */
    if (g_app.isDragging && g_app.draggingApp >= 0 && g_app.draggingApp < g_app.appCount) {
        AppSessionInfo *da = &g_app.apps[g_app.draggingApp];
        int cardW = da->cardRect.right - da->cardRect.left;
        RECT floatR = {
            g_app.dragCurPt.x - g_app.dragOffset.x,
            g_app.dragCurPt.y - g_app.dragOffset.y,
            g_app.dragCurPt.x - g_app.dragOffset.x + cardW,
            g_app.dragCurPt.y - g_app.dragOffset.y + APP_CARD_H
        };

        POINT p0 = {
            (da->cardRect.left + da->cardRect.right) / 2,
            (da->cardRect.top + da->cardRect.bottom) / 2
        };
        POINT p3 = {
            (floatR.left + floatR.right) / 2,
            (floatR.top + floatR.bottom) / 2
        };
        DrawPatchCable(hdc, p0, p3);
        DrawAppCard(hdc, da, floatR, TRUE, FALSE);
    }

    /* Bottom Status Bar */
    RECT sbR = { 0, h - STATUSBAR_H, w, h };
    HBRUSH sbBr = CreateSolidBrush(COL_STATUSBAR);
    FillRect(hdc, &sbR, sbBr);
    DeleteObject(sbBr);

    SetTextColor(hdc, COL_TEXT_MUTED);
    SelectObject(hdc, g_app.fontSmall);
    RECT stR = { 14, h - STATUSBAR_H, w - 14, h };
    DrawTextW(hdc, g_app.statusText, -1, &stR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(hdcWin, 0, 0, w, h, hdc, 0, 0, SRCCOPY);

    SelectObject(hdc, oldBm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    EndPaint(hwnd, &ps);
}

/* -------------------------------------------------------------------------- */
/* Context Menu                                                               */
/* -------------------------------------------------------------------------- */

static void ShowAppContextMenu(HWND hwnd, int appIdx, POINT screenPt) {
    if (appIdx < 0 || appIdx >= g_app.appCount) return;
    AppSessionInfo *app = &g_app.apps[appIdx];

    HMENU hMenu = CreatePopupMenu();
    AppendMenuW(hMenu, MF_STRING, IDM_MUTE, app->muted ? L"Unmute" : L"Mute");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hMenu, MF_STRING, IDM_VOL_100, L"Volume 100%");
    AppendMenuW(hMenu, MF_STRING, IDM_VOL_50,  L"Volume 50%");
    AppendMenuW(hMenu, MF_STRING, IDM_VOL_25,  L"Volume 25%");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);

    HMENU hSub = CreatePopupMenu();
    for (int d = 0; d < g_app.deviceCount; d++) {
        UINT flags = MF_STRING | ((d == app->deviceIndex) ? MF_CHECKED : 0);
        AppendMenuW(hSub, flags, IDM_ROUTE_BASE + d, g_app.devices[d].name);
    }
    AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hSub, L"Patch to Device");
    AppendMenuW(hMenu, MF_STRING, IDM_RESET_DEFAULT, L"Reset to System Default");

    int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                             screenPt.x, screenPt.y, 0, hwnd, NULL);
    DestroyMenu(hMenu);

    if (cmd == IDM_MUTE) {
        SetAppVolumeOrMute(app->pid, app->deviceIndex, -1.0f, 1, -1);
    } else if (cmd == IDM_VOL_100) {
        SetAppVolumeOrMute(app->pid, app->deviceIndex, 1.0f, 0, 0);
    } else if (cmd == IDM_VOL_50) {
        SetAppVolumeOrMute(app->pid, app->deviceIndex, 0.5f, 0, 0);
    } else if (cmd == IDM_VOL_25) {
        SetAppVolumeOrMute(app->pid, app->deviceIndex, 0.25f, 0, 0);
    } else if (cmd == IDM_RESET_DEFAULT) {
        HRESULT hr = RouteAppAndSiblings(app, g_app.currentFlow, NULL);
        Sleep(60);
        _snwprintf(g_app.statusText, 256, L"Reset \"%s\" to System Default (%s)",
                   app->name, SUCCEEDED(hr) ? L"OK" : L"Failed");
    } else if (cmd >= IDM_ROUTE_BASE && cmd < IDM_ROUTE_BASE + g_app.deviceCount) {
        int targetDev = cmd - IDM_ROUTE_BASE;
        HRESULT hr = RouteAppAndSiblings(app, g_app.currentFlow, g_app.devices[targetDev].id);
        Sleep(60);
        _snwprintf(g_app.statusText, 256, L"Patched \"%s\" -> \"%s\" (%s)",
                   app->name, g_app.devices[targetDev].name, SUCCEEDED(hr) ? L"OK" : L"Failed");
    }

    if (cmd != 0) {
        RefreshAudioState();
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

/* -------------------------------------------------------------------------- */
/* App Icon                                                                   */
/* -------------------------------------------------------------------------- */

static HICON g_appIconBig;
static HICON g_appIconSmall;

/* Load the title bar / Alt-Tab icons at the window's current DPI so they stay
 * sharp on scaled displays; called on create and when the window changes monitor. */
static void ApplyWindowIcons(HWND hwnd) {
    UINT dpi = GetDpiForWindow(hwnd);
    HINSTANCE inst = GetModuleHandleW(NULL);
    HICON bigIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                      GetSystemMetricsForDpi(SM_CXICON, dpi),
                                      GetSystemMetricsForDpi(SM_CYICON, dpi), 0);
    HICON smallIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                        GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                        GetSystemMetricsForDpi(SM_CYSMICON, dpi), 0);
    if (bigIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)bigIcon);
        if (g_appIconBig) DestroyIcon(g_appIconBig);
        g_appIconBig = bigIcon;
    }
    if (smallIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)smallIcon);
        if (g_appIconSmall) DestroyIcon(g_appIconSmall);
        g_appIconSmall = smallIcon;
    }
}

/* -------------------------------------------------------------------------- */
/* Window Procedure                                                           */
/* -------------------------------------------------------------------------- */

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        ApplyWindowIcons(hwnd);
        SetTimer(hwnd, REFRESH_TIMER_ID, REFRESH_INTERVAL_MS, NULL);
        SetTimer(hwnd, GUARD_TIMER_ID, GUARD_INTERVAL_MS, NULL);
        return 0;

    case WM_DPICHANGED:
        ApplyWindowIcons(hwnd);
        break;  /* default handling continues below */

    case WM_TIMER:
        if (wParam == GUARD_TIMER_ID) {
            VoiceGuard_Tick(hwnd);
        } else if (wParam == REFRESH_TIMER_ID && !g_app.isDragging && g_app.draggingDeviceSlider < 0) {
            RefreshAudioState();
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        PaintWindow(hwnd);
        return 0;

    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (g_app.draggingDeviceSlider >= 0 && g_app.draggingDeviceSlider < g_app.deviceCount) {
            int d = g_app.draggingDeviceSlider;
            float nv = ComputeSliderValueFromX(&g_app.devices[d].sliderRect, pt.x);
            SetDeviceVolumeOrMute(d, nv, 0);
            _snwprintf(g_app.statusText, 256, L"Device Volume \"%s\": %d%%",
                       g_app.devices[d].name, (int)(nv * 100.0f + 0.5f));
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (g_app.draggingApp >= 0) {
            g_app.dragCurPt = pt;
            if (!g_app.isDragging) {
                int dx = pt.x - g_app.dragStartPt.x;
                int dy = pt.y - g_app.dragStartPt.y;
                if (dx * dx + dy * dy >= 25) {
                    g_app.isDragging = TRUE;
                }
            }
            if (g_app.isDragging) {
                g_app.dropTargetDevice = HitTestDevice(pt);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        } else {
            int hb = HitTestTopButton(pt);
            int hs = (hb == 0) ? HitTestDeviceSlider(pt) : -1;
            int hm = (hb == 0 && hs < 0) ? HitTestDeviceMute(pt) : -1;
            int ha = (hb == 0 && hs < 0 && hm < 0) ? HitTestApp(pt) : -1;
            if (hb != g_app.hoverBtn || hs != g_app.hoverDeviceSlider ||
                hm != g_app.hoverDeviceMute || ha != g_app.hoverApp) {
                g_app.hoverBtn = hb;
                g_app.hoverDeviceSlider = hs;
                g_app.hoverDeviceMute = hm;
                g_app.hoverApp = ha;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        int btn = HitTestTopButton(pt);
        if (btn == 1) {
            g_app.currentFlow = eRender;
            g_app.scrollX = 0;
            RefreshAudioState();
            wcscpy(g_app.statusText, L"Viewing Output (Render) devices");
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        } else if (btn == 2) {
            g_app.currentFlow = eCapture;
            g_app.scrollX = 0;
            RefreshAudioState();
            wcscpy(g_app.statusText, L"Viewing Input (Capture) devices");
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        } else if (btn == 3) {
            RefreshAudioState();
            wcscpy(g_app.statusText, L"Refreshed devices and active audio sessions");
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        } else if (btn == 4) {
            HRESULT hr = PolicyBridge_ClearAll();
            RefreshAudioState();
            _snwprintf(g_app.statusText, 256, L"Reset all per-app audio routes (%s)",
                       SUCCEEDED(hr) ? L"OK" : L"Failed");
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        } else if (btn == 5) {
            VoiceGuard_SetEnabled(!g_guard.enabled);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        int muteDev = HitTestDeviceMute(pt);
        if (muteDev >= 0) {
            SetDeviceVolumeOrMute(muteDev, -1.0f, 1);
            _snwprintf(g_app.statusText, 256, L"%s \"%s\"",
                       g_app.devices[muteDev].muted ? L"Muted" : L"Unmuted",
                       g_app.devices[muteDev].name);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        int sliderDev = HitTestDeviceSlider(pt);
        if (sliderDev >= 0) {
            g_app.draggingDeviceSlider = sliderDev;
            float nv = ComputeSliderValueFromX(&g_app.devices[sliderDev].sliderRect, pt.x);
            SetDeviceVolumeOrMute(sliderDev, nv, 0);
            _snwprintf(g_app.statusText, 256, L"Device Volume \"%s\": %d%%",
                       g_app.devices[sliderDev].name, (int)(nv * 100.0f + 0.5f));
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        int appIdx = HitTestApp(pt);
        if (appIdx >= 0) {
            g_app.draggingApp = appIdx;
            g_app.dragStartPt = pt;
            g_app.dragCurPt = pt;
            g_app.dragOffset.x = pt.x - g_app.apps[appIdx].cardRect.left;
            g_app.dragOffset.y = pt.y - g_app.apps[appIdx].cardRect.top;
            g_app.isDragging = FALSE;
            g_app.dropTargetDevice = -1;
            SetCapture(hwnd);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (g_app.draggingDeviceSlider >= 0) {
            ReleaseCapture();
            g_app.draggingDeviceSlider = -1;
            RefreshAudioState();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_app.draggingApp >= 0) {
            ReleaseCapture();
            if (g_app.isDragging && g_app.dropTargetDevice >= 0 &&
                g_app.dropTargetDevice < g_app.deviceCount &&
                g_app.draggingApp < g_app.appCount) {
                AppSessionInfo *app = &g_app.apps[g_app.draggingApp];
                int targetDev = g_app.dropTargetDevice;
                if (targetDev != app->deviceIndex) {
                    HRESULT hr = RouteAppAndSiblings(
                        app, g_app.currentFlow, g_app.devices[targetDev].id);
                    Sleep(60);
                    _snwprintf(g_app.statusText, 256, L"Patched \"%s\" -> \"%s\" (%s)",
                               app->name, g_app.devices[targetDev].name,
                               SUCCEEDED(hr) ? L"OK" : L"Failed");
                }
            }
            g_app.draggingApp = -1;
            g_app.isDragging = FALSE;
            g_app.dropTargetDevice = -1;
            RefreshAudioState();
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        int appIdx = HitTestApp(pt);
        if (appIdx >= 0) {
            POINT scr = pt;
            ClientToScreen(hwnd, &scr);
            ShowAppContextMenu(hwnd, appIdx, scr);
        }
        return 0;
    }

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);

        int appIdx = HitTestApp(pt);
        if (appIdx >= 0) {
            AppSessionInfo *app = &g_app.apps[appIdx];
            float step = (delta > 0) ? 0.05f : -0.05f;
            float nv = app->volume + step;
            if (nv < 0.0f) nv = 0.0f;
            if (nv > 1.0f) nv = 1.0f;
            SetAppVolumeOrMute(app->pid, app->deviceIndex, nv, 0, -1);
            app->volume = nv;
            _snwprintf(g_app.statusText, 256, L"Volume \"%s\": %d%%",
                       app->name, (int)(nv * 100.0f + 0.5f));
            InvalidateRect(hwnd, NULL, FALSE);
        } else {
            int hdrDev = HitTestDeviceHeader(pt);
            if (hdrDev >= 0 && g_app.devices[hdrDev].hasVolume) {
                float step = (delta > 0) ? 0.05f : -0.05f;
                float nv = g_app.devices[hdrDev].volume + step;
                if (nv < 0.0f) nv = 0.0f;
                if (nv > 1.0f) nv = 1.0f;
                SetDeviceVolumeOrMute(hdrDev, nv, 0);
                _snwprintf(g_app.statusText, 256, L"Device Volume \"%s\": %d%%",
                           g_app.devices[hdrDev].name, (int)(nv * 100.0f + 0.5f));
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (g_app.maxScrollX > 0) {
                g_app.scrollX -= (delta > 0) ? 80 : -80;
                if (g_app.scrollX < 0) g_app.scrollX = 0;
                if (g_app.scrollX > g_app.maxScrollX) g_app.scrollX = g_app.maxScrollX;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, GUARD_TIMER_ID);
        KillTimer(hwnd, REFRESH_TIMER_ID);
        VoiceGuard_Shutdown();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* -------------------------------------------------------------------------- */
/* Entry Point                                                                */
/* -------------------------------------------------------------------------- */

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow) {
    (void)hPrev;
    (void)lpCmdLine;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;

    RoInitialize(RO_INIT_SINGLETHREADED);

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void **)&g_app.enumerator);
    if (FAILED(hr) || !g_app.enumerator) {
        MessageBoxW(NULL, L"Failed to initialize Windows Core Audio (MMDeviceEnumerator).",
                    L"SignalPirate", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    BOOL hasPolicy = PolicyBridge_Init();
    g_app.currentFlow = eRender;
    g_app.hoverApp = -1;
    g_app.hoverDeviceSlider = -1;
    g_app.hoverDeviceMute = -1;
    g_app.draggingDeviceSlider = -1;
    g_app.draggingApp = -1;
    g_app.dropTargetDevice = -1;

    /* Enable Spotify + Discord Voice Guard automatically while SignalPirate is up */
    VoiceGuard_SetEnabled(TRUE);

    if (!hasPolicy) {
        wcscpy(g_app.statusText,
               L"Spotify Guard ON  \x2022  Audio monitoring active (per-app routing API unavailable)");
    }

    g_app.fontTitle  = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.fontHeader = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.fontBody   = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.fontSmall  = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                 0, 0, LR_DEFAULTSIZE | LR_SHARED);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                   LR_SHARED);
    wc.lpszClassName = L"SignalPirate_PatchBay_Class";
    RegisterClassExW(&wc);

    g_app.hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"SignalPirate",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1080, 680,
        NULL, NULL, hInst, NULL);

    /* Enable dark title bar on Windows 10/11 */
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(g_app.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */,
                          &darkMode, sizeof(darkMode));

    RefreshAudioState();

    ShowWindow(g_app.hwnd, nCmdShow);
    UpdateWindow(g_app.hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    FreeIconCache();
    if (g_appIconBig) DestroyIcon(g_appIconBig);
    if (g_appIconSmall) DestroyIcon(g_appIconSmall);
    PolicyBridge_Shutdown();
    if (g_app.enumerator) IMMDeviceEnumerator_Release(g_app.enumerator);
    DeleteObject(g_app.fontTitle);
    DeleteObject(g_app.fontHeader);
    DeleteObject(g_app.fontBody);
    DeleteObject(g_app.fontSmall);
    RoUninitialize();
    CoUninitialize();
    return 0;
}
