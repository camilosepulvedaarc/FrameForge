#include "system_check.h"

#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <sstream>

// ---- NVIDIA driver profiles (NVAPI) ----
// nvapi64.dll ships with the driver. Its functions are reached through nvapi_QueryInterface with the IDs from
// NVIDIA's public SDK (github.com/NVIDIA/nvapi, nvapi_interface.h); the structures match nvapi.h. Read-only.
namespace {
#pragma pack(push, 4)
struct NvBinary { uint32_t length; uint8_t data[4096]; };
union NvValue { uint32_t u32; NvBinary binary; uint16_t wsz[2048]; uint64_t u64; float f32; };
struct NvSetting {  // NVDRS_SETTING_V1
    uint32_t version; uint16_t name[2048]; uint32_t id, type, location, isCurrentPredefined, isPredefinedValid;
    NvValue predefined, current;
};
#pragma pack(pop)
struct NvApplication {  // NVDRS_APPLICATION_V4
    uint32_t version, isPredefined; uint16_t appName[2048], friendlyName[2048], launcher[2048], fileInFolder[2048];
    uint32_t flags; uint16_t commandLine[2048];
};
static_assert(sizeof(NvSetting) == 12320 && sizeof(NvApplication) == 20492, "NVAPI structure layout");

// Smooth Motion isn't in NVIDIA's public settings list; these IDs are the ones NVIDIA Profile Inspector shows
// (checked on Cam's PC: NVIDIA's own profiles for Chrome, Edge and the Xbox app set "enabled APIs" to 0).
constexpr uint32_t kSmoothMotionEnable = 0xB0D384C0, kSmoothMotionApis = 0xB0CC0875;
constexpr int kNotFound = -160;  // NVAPI_SETTING_NOT_FOUND

class Nvapi {
public:
    Nvapi() {
        dll_ = LoadLibraryW(L"nvapi64.dll");
        if (!dll_) return;
        query_ = reinterpret_cast<Query>(GetProcAddress(dll_, "nvapi_QueryInterface"));
        if (!query_) return;
        // Every function this uses must exist in this driver, or none is called.
        for (uint32_t id : {0x0150e828u, 0x0694d52eu, 0x375dbd6bu, 0x617bff9fu, 0xeee566b2u, 0x73bf8338u, 0xdad9cff8u})
            if (!query_(id)) return;
        if (Call<int (*)()>(0x0150e828)() != 0) return;  // NvAPI_Initialize
        if (Call<int (*)(void**)>(0x0694d52e)(&session_) != 0) { session_ = nullptr; return; }  // DRS_CreateSession
        if (Call<int (*)(void*)>(0x375dbd6b)(session_) != 0) return;                            // DRS_LoadSettings
        ok_ = true;
    }
    // The DLL stays loaded (it's the driver's; unloading it while NVAPI is initialized isn't worth the risk).
    ~Nvapi() {
        if (session_) Call<int (*)(void*)>(0xdad9cff8)(session_);  // DRS_DestroySession
    }
    bool Ok() const { return ok_; }
    void* GlobalProfile() {
        void* p = nullptr;
        return Call<int (*)(void*, void**)>(0x617bff9f)(session_, &p) == 0 ? p : nullptr;  // DRS_GetCurrentGlobalProfile
    }
    void* AppProfile(const wchar_t* exe) {
        static NvApplication app;
        memset(&app, 0, sizeof app);
        app.version = sizeof(NvApplication) | (4u << 16);
        void* p = nullptr;
        return Call<int (*)(void*, const wchar_t*, void**, NvApplication*)>(0xeee566b2)(session_, exe, &p, &app) == 0
                   ? p : nullptr;  // DRS_FindApplicationByName
    }
    // The setting's value in this profile (or the global one it inherits), or -1 if not set anywhere.
    int64_t Get(void* profile, uint32_t id) {
        if (!profile) return -1;
        static NvSetting s;
        memset(&s, 0, sizeof s);
        s.version = sizeof(NvSetting) | (1u << 16);
        int r = Call<int (*)(void*, void*, uint32_t, NvSetting*)>(0x73bf8338)(session_, profile, id, &s);  // DRS_GetSetting
        return r == 0 ? int64_t(s.current.u32) : -1;
    }

private:
    using Query = void* (*)(uint32_t);
    template <class F> F Call(uint32_t id) { return reinterpret_cast<F>(query_(id)); }
    HMODULE dll_ = nullptr;
    Query query_ = nullptr;
    void* session_ = nullptr;
    bool ok_ = false;
};

// NVIDIA's display adapter key (the driver keeps the RTX Video settings there).
bool ReadNvidiaAdapterDword(const wchar_t* value, DWORD& out) {
    const wchar_t* base = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    HKEY cls;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base, 0, KEY_READ, &cls) != ERROR_SUCCESS) return false;
    bool found = false;
    wchar_t sub[16];
    for (DWORD i = 0; !found; ++i) {
        DWORD len = 16;
        if (RegEnumKeyExW(cls, i, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t desc[256] = {};
        DWORD size = sizeof(desc);
        if (RegGetValueW(cls, sub, L"DriverDesc", RRF_RT_REG_SZ, nullptr, desc, &size) != ERROR_SUCCESS) continue;
        if (!wcsstr(desc, L"NVIDIA")) continue;
        size = sizeof(out);
        found = RegGetValueW(cls, sub, value, RRF_RT_REG_DWORD, nullptr, &out, &size) == ERROR_SUCCESS;
    }
    RegCloseKey(cls);
    return found;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}

std::wstring ChromeExe() {
    for (auto id : {FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86, FOLDERID_LocalAppData}) {
        std::wstring p = KnownFolder(id) + L"\\Google\\Chrome\\Application\\chrome.exe";
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"";
}
}  // namespace

std::vector<SystemCheck> RunSystemChecks(HWND source, HMONITOR monitor) {
    std::vector<SystemCheck> out;

    // 1. RTX Video Super Resolution (NVIDIA App > System > Video). 0 off, 1-4 quality level, 5 auto.
    DWORD vsr = 0;
    if (!ReadNvidiaAdapterDword(L"_User_Global_VAL_SuperResolution", vsr)) {
        out.push_back({L"RTX Video Super Resolution", L"info", L"Couldn't read it (no NVIDIA driver setting found).", L"nvidia"});
    } else if (vsr == 0) {
        out.push_back({L"RTX Video Super Resolution", L"warn", L"Off. Turn it on (Quality 4) for a sharper stream.", L"nvidia"});
    } else if (vsr == 5) {
        out.push_back({L"RTX Video Super Resolution", L"ok", L"On (auto quality). Quality 4 is the sharpest.", L"nvidia"});
    } else {
        out.push_back({L"RTX Video Super Resolution", vsr >= 4 ? L"ok" : L"warn",
                       L"On, quality " + std::to_wstring(vsr) + (vsr >= 4 ? L" (the highest)." : L". Quality 4 is the sharpest."),
                       vsr >= 4 ? L"" : L"nvidia"});
    }

    // 2. VSR only upscales video that is shown bigger than it arrives: Chrome must be fullscreen (F11).
    if (source && IsWindow(source)) {
        RECT w{};
        GetWindowRect(source, &w);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(source, MONITOR_DEFAULTTONEAREST), &mi);
        // Covers the whole screen and isn't just maximized (a maximized window also reaches past the edges on a
        // screen without a taskbar, but still shows tabs and the address bar).
        bool full = !IsZoomed(source) && w.left <= mi.rcMonitor.left && w.top <= mi.rcMonitor.top &&
                    w.right >= mi.rcMonitor.right && w.bottom >= mi.rcMonitor.bottom;
        out.push_back({L"Stream window fullscreen", full ? L"ok" : L"warn",
                       full ? L"Yes, so VSR can upscale the stream." : L"No. Press F11 in Chrome so VSR upscales the stream.", L""});
    }

    // 3. Smooth Motion (driver frame generation). FrameForge makes the in-between frames itself; two frame
    // generators stacked add delay. NVIDIA's own profiles turn it off for browsers.
    Nvapi nv;
    if (!nv.Ok()) {
        out.push_back({L"NVIDIA Smooth Motion", L"info", L"Couldn't read NVIDIA's driver profiles.", L"nvidia"});
    } else {
        std::wstring on;
        for (const wchar_t* exe : {L"chrome.exe", L"FrameForge.exe"}) {
            void* p = nv.AppProfile(exe);
            if (nv.Get(p ? p : nv.GlobalProfile(), kSmoothMotionEnable) > 0) on += on.empty() ? exe : std::wstring(L", ") + exe;
        }
        if (nv.Get(nv.GlobalProfile(), kSmoothMotionEnable) > 0) on += on.empty() ? L"all games" : L", all games";
        bool chromeBlocked = nv.Get(nv.AppProfile(L"chrome.exe"), kSmoothMotionApis) == 0;
        if (on.empty())
            out.push_back({L"NVIDIA Smooth Motion", L"ok",
                           std::wstring(L"Off for Chrome and FrameForge, as it should be (FrameForge makes the in-between frames).") +
                               (chromeBlocked ? L" NVIDIA blocks it for browsers anyway." : L""), L""});
        else
            out.push_back({L"NVIDIA Smooth Motion", L"warn",
                           L"On for " + on + L". Turn it off there: stacked with FrameForge it adds delay.", L"nvidia"});
    }

    // 4. Chrome "Use graphics acceleration when available": needed for VSR and for smooth video.
    std::wstring localState = KnownFolder(FOLDERID_LocalAppData) + L"\\Google\\Chrome\\User Data\\Local State";
    std::ifstream f(localState, std::ios::binary);
    if (f) {
        std::stringstream ss;
        ss << f.rdbuf();
        bool off = ss.str().find("\"hardware_acceleration_mode\":{\"enabled\":false") != std::string::npos;
        out.push_back({L"Chrome graphics acceleration", off ? L"warn" : L"ok",
                       off ? L"Off. VSR needs it: turn on \"Use graphics acceleration when available\"." : L"On.",
                       off ? L"chrome" : L""});
    }

    // 5. Hardware-accelerated GPU scheduling (Windows). Needed by NVIDIA's frame generation features; for
    // FrameForge itself it's informational.
    DWORD hags = 0, size = sizeof(hags);
    LSTATUS r = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode",
                             RRF_RT_REG_DWORD, nullptr, &hags, &size);
    out.push_back({L"GPU scheduling (Windows)", L"info",
                   r != ERROR_SUCCESS ? L"Windows default." : hags == 2 ? L"On." : L"Off.", L"graphics"});

    // 6. The screen should run at its highest refresh rate: FrameForge times frames on it (240 Hz = 4.2 ms steps).
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
        DWORD now = dm.dmDisplayFrequency, best = now;
        for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &dm); ++i)
            if (LONG(dm.dmPelsWidth) == mi.rcMonitor.right - mi.rcMonitor.left &&
                LONG(dm.dmPelsHeight) == mi.rcMonitor.bottom - mi.rcMonitor.top)
                best = std::max(best, dm.dmDisplayFrequency);
        out.push_back({L"Screen refresh rate", now >= best ? L"ok" : L"warn",
                       std::to_wstring(now) + L" Hz" + (now >= best ? L" (the highest)." : L". Your screen can do " + std::to_wstring(best) + L" Hz."),
                       now >= best ? L"" : L"display"});

        // 7. Windows HDR on this screen. FrameForge captures and draws 8-bit SDR; Windows maps it into HDR, which
        // can look a little different from Chrome's own picture. Informational: compare with the split.
        UINT32 nPaths = 0, nModes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) == ERROR_SUCCESS) {
            std::vector<DISPLAYCONFIG_PATH_INFO> paths(nPaths);
            std::vector<DISPLAYCONFIG_MODE_INFO> modes(nModes);
            if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data(), &nModes, modes.data(), nullptr) == ERROR_SUCCESS) {
                for (UINT32 i = 0; i < nPaths; ++i) {
                    DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
                    src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(src), paths[i].sourceInfo.adapterId,
                                  paths[i].sourceInfo.id};
                    if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, mi.szDevice) != 0)
                        continue;
                    // Windows 11 24H2+: the exact mode (HDR vs. colour management on an SDR screen). Older Windows:
                    // "advanced colour" on, which usually means HDR.
                    bool supported = false, hdr = false;
                    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 c2{};
                    c2.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(c2), paths[i].targetInfo.adapterId,
                                 paths[i].targetInfo.id};
                    if (DisplayConfigGetDeviceInfo(&c2.header) == ERROR_SUCCESS) {
                        supported = c2.highDynamicRangeSupported;
                        hdr = c2.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
                    } else {
                        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
                        color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(color),
                                        paths[i].targetInfo.adapterId, paths[i].targetInfo.id};
                        if (DisplayConfigGetDeviceInfo(&color.header) != ERROR_SUCCESS) break;
                        supported = color.advancedColorSupported;
                        hdr = color.advancedColorEnabled;
                    }
                    if (!supported)
                        out.push_back({L"Windows HDR", L"info", L"This screen doesn't support HDR.", L""});
                    else if (hdr)
                        out.push_back({L"Windows HDR", L"info",
                                       L"On. FrameForge works in SDR; if colours look flatter than in Chrome (use the split), try HDR off.",
                                       L"hdr"});
                    else
                        out.push_back({L"Windows HDR", L"ok", L"Off (FrameForge works in SDR, so colours match).", L"hdr"});
                    break;
                }
            }
        }
    }
    return out;
}

bool OpenFix(const std::wstring& fix) {
    std::wstring file, args;
    if (fix == L"nvidia") {
        file = KnownFolder(FOLDERID_ProgramFiles) + L"\\NVIDIA Corporation\\NVIDIA App\\CEF\\NVIDIA App.exe";
        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    } else if (fix == L"chrome") {
        file = ChromeExe();
        args = L"chrome://settings/system";
        if (file.empty()) return false;
    } else if (fix == L"graphics") {
        file = L"ms-settings:display-advancedgraphics";
    } else if (fix == L"hdr") {
        file = L"ms-settings:display-hdr";
    } else if (fix == L"display") {
        file = L"ms-settings:display-advanced";
    } else {
        return false;
    }
    return INT_PTR(ShellExecuteW(nullptr, L"open", file.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL)) > 32;
}
