// FrameForge app: window with live preview, toggles and live numbers. Fullscreen = the click-through overlay.
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <avrt.h>
#pragma comment(lib, "avrt.lib")
#include <algorithm>
#include <cmath>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "engine.h"
#include "system_check.h"
#include "ui/app_window.h"
#include "ui/fullscreen_controls.h"

// ---- Tiny JSON helpers (messages are small and flat) ----
static std::wstring JsonValue(const std::wstring& j, const std::wstring& key) {
    std::wstring k = L"\"" + key + L"\":";
    size_t p = j.find(k);
    if (p == std::wstring::npos) return L"";
    p += k.size();
    if (p < j.size() && j[p] == L'"') {
        std::wstring out;
        for (++p; p < j.size() && j[p] != L'"'; ++p) {
            if (j[p] == L'\\' && p + 1 < j.size()) ++p;
            out += j[p];
        }
        return out;
    }
    size_t e = j.find_first_of(L",}", p);
    return j.substr(p, e - p);
}
static double JsonNum(const std::wstring& j, const std::wstring& key) { return _wtof(JsonValue(j, key).c_str()); }
static bool JsonBool(const std::wstring& j, const std::wstring& key) { return JsonValue(j, key) == L"true"; }
static std::wstring Esc(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { o += L'\\'; o += c; }
        else if (c < 0x20) o += L' ';
        else o += c;
    }
    return o;
}
static const wchar_t* ModeId(Mode m) { return m == Mode::Fast ? L"fast" : m == Mode::Blend ? L"blend" : L"off"; }

// ---- Saved settings (settings.json next to the app; removed by the uninstaller with everything else) ----
static std::wstring SettingsJson(const Settings& s, bool statsOverlay) {
    wchar_t j[600];
    swprintf_s(j,
               L"{\"mode\":\"%s\",\"fps\":%.0f,\"sharpen\":%s,\"sharpness\":%.2f,\"calm\":%s,\"deband\":%s,"
               L"\"pacing\":%s,\"fade\":%.2f,\"ghost\":%.2f,\"stats\":%s,\"search\":%d,\"thr\":%.2f,"
               L"\"crop\":\"%ld, %ld, %ld, %ld\"}",
               ModeId(s.mode), s.targetFps, s.sharpen ? L"true" : L"false", s.sharpenAmount,
               s.calmMotion ? L"true" : L"false", s.deband ? L"true" : L"false", s.smoothPacing ? L"true" : L"false",
               s.fadeLength, s.ghostReduction, statsOverlay ? L"true" : L"false", s.searchPixels, s.repeatFactor,
               s.crop.left, s.crop.top, s.crop.right, s.crop.bottom);
    return j;
}
static void SaveSettings(const std::wstring& path, const Settings& s, bool statsOverlay) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return;
    std::wstring j = SettingsJson(s, statsOverlay);
    std::string a;
    for (wchar_t c : j) a += char(c);  // the JSON is ASCII only
    fwrite(a.data(), 1, a.size(), f);
    fclose(f);
}
// Fills in what the file has; anything missing or out of range keeps its default.
static void LoadSettings(const std::wstring& path, Settings& s, bool& statsOverlay) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return;
    char buf[2048] = {};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    std::wstring j(buf, buf + n);
    auto has = [&](const wchar_t* k) { return j.find(std::wstring(L"\"") + k + L"\":") != std::wstring::npos; };
    if (has(L"mode")) {
        std::wstring m = JsonValue(j, L"mode");
        s.mode = m == L"fast" ? Mode::Fast : m == L"off" ? Mode::Off : Mode::Blend;
    }
    if (has(L"fps")) { double v = JsonNum(j, L"fps"); if (v == 60 || v == 120) s.targetFps = v; }
    if (has(L"sharpen")) s.sharpen = JsonBool(j, L"sharpen");
    if (has(L"sharpness")) s.sharpenAmount = std::clamp(JsonNum(j, L"sharpness"), 0.0, 1.0);
    if (has(L"calm")) s.calmMotion = JsonBool(j, L"calm");
    if (has(L"deband")) s.deband = JsonBool(j, L"deband");
    if (has(L"pacing")) s.smoothPacing = JsonBool(j, L"pacing");
    if (has(L"fade")) s.fadeLength = std::clamp(JsonNum(j, L"fade"), 0.25, 1.0);
    if (has(L"ghost")) s.ghostReduction = std::clamp(JsonNum(j, L"ghost"), 0.0, 1.0);
    if (has(L"stats")) statsOverlay = JsonBool(j, L"stats");
    if (has(L"search")) { int v = _wtoi(JsonValue(j, L"search").c_str()); if (v == 64 || v == 128 || v == 256) s.searchPixels = v; }
    if (has(L"thr")) s.repeatFactor = std::clamp(JsonNum(j, L"thr"), 0.05, 0.95);
    if (has(L"crop")) {
        RECT c{};
        if (swscanf_s(JsonValue(j, L"crop").c_str(), L"%ld , %ld , %ld , %ld", &c.left, &c.top, &c.right, &c.bottom) == 4) s.crop = c;
    }
}

static std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p;
    return s.substr(0, s.find_last_of(L'\\') + 1);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const ULONGLONG startedAt = GetTickCount64();
    // --source "text": start on the first window whose title contains this (default: "xbox").
    std::wstring startSource = L"xbox";
    bool sourceGiven = false;
    std::wstring startMode;  // --mode fast|blend|off (used by tests)
    double startFps = 0;     // --fps 60|120 (used by tests)
    int startPacing = -1;    // --pacing on|off (used by tests)
    bool legacyLoop = false; // --loop legacy: the old timing (no frame wait, Off at 60), to measure before/after
    bool startFullscreen = false;  // --fullscreen 1: go fullscreen once the source is found (used by tests)
    double startFade = 0;          // --fade 0.5|1 (used by tests)
    int startDeband = -1;          // --deband on|off (used by tests)
    double startSharp = -1;        // --sharpness 0..1 (used by tests)
    // Draw this long before the next screen refresh, from the newest capture (--latch off|<ms>, for tests).
    // 0 = draw right after the previous refresh (the old timing).
    double latchMs = 2.0;
    int restartCount = 0;  // --restarted N: how many times FrameForge restarted itself after GPU resets in a row
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i + 1 < argc; ++i)
            if (std::wstring(argv[i]) == L"--source") startSource = argv[i + 1], sourceGiven = true;
            else if (std::wstring(argv[i]) == L"--mode") startMode = argv[i + 1];
            else if (std::wstring(argv[i]) == L"--fps") startFps = _wtof(argv[i + 1]);
            else if (std::wstring(argv[i]) == L"--pacing") startPacing = std::wstring(argv[i + 1]) != L"off" ? 1 : 0;
            else if (std::wstring(argv[i]) == L"--loop") legacyLoop = std::wstring(argv[i + 1]) == L"legacy";
            else if (std::wstring(argv[i]) == L"--fullscreen") startFullscreen = std::wstring(argv[i + 1]) == L"1";
            else if (std::wstring(argv[i]) == L"--fade") startFade = _wtof(argv[i + 1]);
            else if (std::wstring(argv[i]) == L"--deband") startDeband = std::wstring(argv[i + 1]) != L"off" ? 1 : 0;
            else if (std::wstring(argv[i]) == L"--sharpness") startSharp = _wtof(argv[i + 1]);
            else if (std::wstring(argv[i]) == L"--latch")
                latchMs = std::wstring(argv[i + 1]) == L"off" ? 0.0 : std::clamp(_wtof(argv[i + 1]), 0.0, 4.0);
            else if (std::wstring(argv[i]) == L"--restarted") restartCount = _wtoi(argv[i + 1]);
        LocalFree(argv);
        std::transform(startSource.begin(), startSource.end(), startSource.begin(), ::towlower);
    }
    // Named mutex: the installer and uninstaller wait while FrameForge runs (AppMutex in FrameForge.iss), and a
    // second copy started at the same moment can't slip past the check below.
    winrt::handle appMutex{CreateMutexW(nullptr, FALSE, L"FrameForgeAppMutex")};
    const bool otherCopy = GetLastError() == ERROR_ALREADY_EXISTS;
    // Opened again from the shortcut: bring back the FrameForge that's already running instead of a second one.
    // (Test runs pass --source and may run next to Cam's copy; a restart after a GPU reset passes --restarted.)
    if (!sourceGiven && restartCount == 0 && otherCopy) {
        for (int i = 0; i < 30; ++i) {  // the other copy may still be creating its window
            if (HWND existing = FindWindowW(L"FrameForgeApp", nullptr)) {
                ShowWindow(existing, IsIconic(existing) ? SW_RESTORE : SW_SHOW);
                SetForegroundWindow(existing);
                return 0;
            }
            Sleep(100);
        }
    }
    winrt::init_apartment(winrt::apartment_type::single_threaded);  // WebView2 needs an STA thread
    bool restartAfterExit = false;  // set after a GPU reset
    bool restartFullscreen = false; // ...while fullscreen: come back fullscreen
    try {
        winrt::com_ptr<ID3D11Device> device;
        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
                                               device.put(), nullptr, nullptr));
        device.as<IDXGIDevice1>()->SetMaximumFrameLatency(1);

        const std::wstring dir = ExeDir();
        Engine engine(device.get(), dir);
        // Cam's last settings. Test runs (--source) start from the defaults and never save.
        const std::wstring settingsPath = dir + L"settings.json";
        const bool keepSettings = !sourceGiven;
        bool savedStats = false;
        if (keepSettings) {
            LoadSettings(settingsPath, engine.Config(), savedStats);
            engine.SetSearch(engine.Config().searchPixels);
        }
        if (!startMode.empty())
            engine.SetMode(startMode == L"fast" ? Mode::Fast : startMode == L"off" ? Mode::Off : Mode::Blend);
        if (startFps > 0) engine.Config().targetFps = startFps;
        if (startPacing >= 0) engine.Config().smoothPacing = startPacing == 1;
        if (startFade > 0) engine.Config().fadeLength = std::clamp(startFade, 0.25, 1.0);
        if (startDeband >= 0) engine.Config().deband = startDeband == 1;
        if (startSharp >= 0) engine.Config().sharpenAmount = std::clamp(startSharp, 0.0, 1.0);
        std::unique_ptr<Presenter> preview, overlay;
        std::unique_ptr<FullscreenControls> fsControls;  // hidden cursor + X button while fullscreen
        RECT slot{};
        bool slotVisible = false, split = true, statsOverlay = savedStats;
        bool hotkeyStopOk = false;  // Ctrl+Alt+F registered: the only way out of fullscreen
        DWORD awaySince = 0;        // fullscreen: when another app came to the front (0 = it hasn't)
        std::future<std::vector<SystemCheck>> checksJob;  // PC check runs off the frame loop's thread
        bool checksAgain = false;
        float splitX = 0.5f, dpr = 1.0f;
        std::wstring overlayText, page = L"stream";
        AppWindow* win = nullptr;

        auto post = [&](const std::wstring& json) { if (win) win->Post(json); };
        auto sendSource = [&] {
            post(L"{\"type\":\"source\",\"name\":\"" + Esc(engine.Source() ? CleanTitle(engine.Source()) : L"") +
                 L"\",\"live\":" + (engine.Live() ? L"true" : L"false") + L"}");
        };
        auto sendMode = [&] { post(std::wstring(L"{\"type\":\"mode\",\"mode\":\"") + ModeId(engine.Config().mode) + L"\"}"); };
        auto sendWindows = [&] {
            std::wstring list;
            for (auto& w : ListCapturableWindows()) {
                if (w.hwnd == win->Hwnd()) continue;
                if (!list.empty()) list += L",";
                list += L"{\"id\":\"" + std::to_wstring(reinterpret_cast<uintptr_t>(w.hwnd)) + L"\",\"title\":\"" +
                        Esc(w.title) + L"\"}";
            }
            post(L"{\"type\":\"windows\",\"list\":[" + list + L"]}");
        };
        auto enterFullscreen = [&] {
            if (overlay || !engine.Live()) return;
            // Fullscreen covers the screen and never takes focus: Ctrl+Alt+F is the way back. If another app owns
            // that key, try again, and refuse rather than trap Cam behind the picture.
            if (!hotkeyStopOk)
                hotkeyStopOk = RegisterHotKey(win->Hwnd(), Presenter::kHotkeyStop, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F') != FALSE;
            if (!hotkeyStopOk && !sourceGiven) {
                post(L"{\"type\":\"error\",\"text\":\"Another app is using Ctrl+Alt+F, so fullscreen stays off (there would be no way back). Close that app and try again.\"}");
                return;
            }
            if (IsIconic(engine.Source())) ShowWindow(engine.Source(), SW_RESTORE);  // a minimized stream sends no frames
            overlay = std::make_unique<Presenter>(device.get(), MonitorFromWindow(engine.Source(), MONITOR_DEFAULTTONEAREST),
                                                  false, false);
            awaySince = 0;
            fsControls = std::make_unique<FullscreenControls>(MonitorFromWindow(engine.Source(), MONITOR_DEFAULTTONEAREST));
            win->HidePreview();
            SetForegroundWindow(engine.Source());  // the stream gets the controller
            engine.Log(L"Fullscreen on");
            post(L"{\"type\":\"fullscreen\",\"on\":true}");
        };
        auto leaveFullscreen = [&](const wchar_t* why) {
            if (!overlay) return;
            fsControls.reset();
            overlay.reset();
            // Still streaming: the stream keeps focus (controller keeps working). Otherwise, show FrameForge.
            if (!engine.Live()) SetForegroundWindow(win->Hwnd());
            engine.Log(std::wstring(L"Fullscreen off (") + why + L")");
            post(L"{\"type\":\"fullscreen\",\"on\":false}");
        };
        auto snapshot = [&] {
            Presenter* helper = overlay ? overlay.get() : preview.get();
            if (!helper) return;
            std::wstring base = engine.Snapshot(*helper);
            if (!base.empty()) post(L"{\"type\":\"snapshot\",\"path\":\"" + Esc(base) + L"-*.bmp\"}");
        };

        // A point on a picture of the stream (area sw x sh, letterboxed like the presenter draws it) -> the stream
        // window's client coordinates. False if the point is on the black bars.
        auto toStream = [&](double px, double py, double sw, double sh, POINT& out) {
            RECT reg = engine.Region(), cl = engine.ClientInTexture();
            double rw = reg.right - reg.left, rh = reg.bottom - reg.top;
            if (!engine.Live() || sw <= 0 || sh <= 0 || rw <= 0 || rh <= 0) return false;
            double scale = std::min(sw / rw, sh / rh), dw = rw * scale, dh = rh * scale;
            double ox = (sw - dw) / 2, oy = (sh - dh) / 2;
            if (px < ox || px >= ox + dw || py < oy || py >= oy + dh) return false;
            out = {LONG(reg.left + (px - ox) / scale) - cl.left, LONG(reg.top + (py - oy) / scale) - cl.top};
            return true;
        };
        // Sends one mouse action to the stream at client point c, and makes sure the stream has focus (it's what
        // Xbox needs to keep playing). The click comes from Cam's own input, so Windows allows the focus change.
        auto toStreamInput = [&](UINT msg, POINT c, short wheel) {
            HWND src = engine.Source();
            if (!src) return;
            if (GetForegroundWindow() != src) SetForegroundWindow(src);
            LPARAM lp = MAKELPARAM(c.x, c.y);
            switch (msg) {
            case WM_LBUTTONDOWN:
                PostMessageW(src, WM_MOUSEMOVE, 0, lp);
                PostMessageW(src, WM_LBUTTONDOWN, MK_LBUTTON, lp);
                break;
            case WM_RBUTTONDOWN:
                PostMessageW(src, WM_MOUSEMOVE, 0, lp);
                PostMessageW(src, WM_RBUTTONDOWN, MK_RBUTTON, lp);
                break;
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
                PostMessageW(src, msg, 0, lp);
                break;
            case WM_MOUSEWHEEL: {  // the wheel takes screen coordinates
                POINT s = c;
                ClientToScreen(src, &s);
                PostMessageW(src, WM_MOUSEWHEEL, MAKEWPARAM(0, WORD(wheel)), MAKELPARAM(s.x, s.y));
                break;
            }
            }
        };

        // Errors inside a WebView2 message or hotkey must not unwind through Windows' or WebView2's own code.
        auto guarded = [&](const wchar_t* what, auto&& fn) {
            try {
                fn();
            } catch (winrt::hresult_error const& e) {
                engine.Log(std::wstring(what) + L" failed: " + std::wstring(e.message()));
                post(L"{\"type\":\"error\",\"text\":\"" + Esc(std::wstring(what) + L" failed: " + std::wstring(e.message())) + L"\"}");
            } catch (std::exception const& e) {
                std::string w = e.what();
                engine.Log(std::wstring(what) + L" failed: " + std::wstring(w.begin(), w.end()));
                post(L"{\"type\":\"error\",\"text\":\"" + Esc(std::wstring(what) + L" failed") + L"\"}");
            }
        };
        auto onMessageUnguarded = [&](const std::wstring& m) {
            std::wstring type = JsonValue(m, L"type");
            if (type == L"ready") {
                // Start on the Xbox stream (or the --source window) if one is open.
                if (!engine.Source())
                    for (auto& w : ListCapturableWindows()) {
                        std::wstring t = w.title;
                        std::transform(t.begin(), t.end(), t.begin(), ::towlower);
                        if (w.hwnd != win->Hwnd() && t.find(startSource) != std::wstring::npos && engine.SetSource(w.hwnd))
                            break;
                    }
                sendSource();
                sendMode();
                post(L"{\"type\":\"settings\",\"s\":" + SettingsJson(engine.Config(), statsOverlay) + L"}");
                if (startFullscreen) enterFullscreen();
                if (!engine.FsrError().empty()) {
                    std::string e = engine.FsrError();
                    post(L"{\"type\":\"error\",\"text\":\"Sharpening is unavailable: " + Esc(std::wstring(e.begin(), e.end())) + L"\"}");
                }
            } else if (type == L"page") {
                page = JsonValue(m, L"name");
            } else if (type == L"gameClick") {
                // A click on the game picture: give the stream focus and click it at the same spot, so the
                // stream's own "click to continue" and menus work from inside FrameForge.
                double sw = slot.right - slot.left, sh = slot.bottom - slot.top;
                POINT c;
                if (toStream(JsonNum(m, L"u") * sw, JsonNum(m, L"v") * sh, sw, sh, c)) {
                    toStreamInput(WM_LBUTTONDOWN, c, 0);
                    toStreamInput(WM_LBUTTONUP, c, 0);
                    engine.Log(L"Click passed to the stream at " + std::to_wstring(c.x) + L"," + std::to_wstring(c.y));
                }
            } else if (type == L"slot") {
                dpr = float(JsonNum(m, L"dpr"));
                double x = JsonNum(m, L"x"), y = JsonNum(m, L"y"), w = JsonNum(m, L"w"), h = JsonNum(m, L"h");
                slot = {LONG(std::lround(x * dpr)), LONG(std::lround(y * dpr)), LONG(std::lround((x + w) * dpr)),
                        LONG(std::lround((y + h) * dpr))};
                slotVisible = w > 0 && h > 0;
            } else if (type == L"mode") {
                std::wstring v = JsonValue(m, L"mode");
                engine.SetMode(v == L"blend" ? Mode::Blend : v == L"off" ? Mode::Off : Mode::Fast);
            } else if (type == L"split") {
                split = JsonBool(m, L"on");
            } else if (type == L"splitPos") {
                splitX = float(JsonNum(m, L"x"));
            } else if (type == L"fullscreen") {
                overlay ? leaveFullscreen(L"button in the app") : enterFullscreen();
            } else if (type == L"snapshot") {
                snapshot();
            } else if (type == L"sharpen") {
                engine.Config().sharpen = JsonBool(m, L"on");
            } else if (type == L"sharpness") {
                engine.Config().sharpenAmount = std::clamp(JsonNum(m, L"value"), 0.0, 1.0);
            } else if (type == L"pacing") {
                engine.Config().smoothPacing = JsonBool(m, L"on");
            } else if (type == L"calmMotion") {
                engine.Config().calmMotion = JsonBool(m, L"on");
            } else if (type == L"ghost") {
                engine.Config().ghostReduction = std::clamp(JsonNum(m, L"value"), 0.0, 1.0);
            } else if (type == L"deband") {
                engine.Config().deband = JsonBool(m, L"on");
            } else if (type == L"fade") {
                engine.Config().fadeLength = std::clamp(JsonNum(m, L"value"), 0.25, 1.0);
            } else if (type == L"statsOverlay") {
                statsOverlay = JsonBool(m, L"on");
            } else if (type == L"checks") {  // PC check: NVIDIA VSR / Smooth Motion, Chrome, Windows, screen
                // Runs on a worker thread (loading NVIDIA's driver interface can take 100+ ms); the result is
                // posted from the frame loop. A request while one runs is done once that one finishes.
                if (checksJob.valid()) {
                    checksAgain = true;
                } else {
                    HWND src = engine.Source();
                    HMONITOR mon = MonitorFromWindow(src ? src : win->Hwnd(), MONITOR_DEFAULTTONEAREST);
                    checksJob = std::async(std::launch::async, [src, mon] { return RunSystemChecks(src, mon); });
                }
            } else if (type == L"fix") {
                if (!OpenFix(JsonValue(m, L"target")))
                    post(L"{\"type\":\"error\",\"text\":\"Couldn't open that setting on this PC.\"}");
            } else if (type == L"pickWindow") {
                sendWindows();
            } else if (type == L"pick") {
                HWND h = reinterpret_cast<HWND>(uintptr_t(_wcstoui64(JsonValue(m, L"id").c_str(), nullptr, 10)));
                if (!IsWindow(h) || !engine.SetSource(h))
                    post(L"{\"type\":\"error\",\"text\":\"Windows wouldn't let FrameForge capture that window.\"}");
                sendSource();
            } else if (type == L"setting") {
                std::wstring key = JsonValue(m, L"key"), value = JsonValue(m, L"value");
                Settings& s = engine.Config();
                if (key == L"fps") s.targetFps = _wtof(value.c_str());
                else if (key == L"search") engine.SetSearch(_wtoi(value.c_str()));
                else if (key == L"thr") s.repeatFactor = std::clamp(_wtof(value.c_str()), 0.05, 0.95);
                else if (key == L"crop") {
                    RECT c{};
                    if (swscanf_s(value.c_str(), L"%ld , %ld , %ld , %ld", &c.left, &c.top, &c.right, &c.bottom) == 4) s.crop = c;
                }
            }
            static const wchar_t* kSaved[] = {L"mode", L"sharpen", L"sharpness", L"pacing", L"calmMotion", L"ghost",
                                              L"deband", L"fade", L"statsOverlay", L"setting"};
            if (keepSettings)
                for (const wchar_t* k : kSaved)
                    if (type == k) { SaveSettings(settingsPath, engine.Config(), statsOverlay); break; }
        };
        auto onMessage = [&](const std::wstring& m) { guarded(L"That action", [&] { onMessageUnguarded(m); }); };
        auto onHotkey = [&](int id) {
            guarded(L"That hotkey", [&] {
                if (id == Presenter::kHotkeyStop) overlay ? leaveFullscreen(L"Ctrl+Alt+F") : enterFullscreen();
                else if (id == Presenter::kHotkeyMode) {
                    engine.CycleMode();
                    sendMode();
                    if (keepSettings) SaveSettings(settingsPath, engine.Config(), statsOverlay);
                }
                else if (id == Presenter::kHotkeySnapshot) snapshot();
            });
        };

        AppWindow window(device.get(), dir + L"ui", dir + L"webview-data", onMessage, onHotkey);
        win = &window;
        hotkeyStopOk = RegisterHotKey(window.Hwnd(), Presenter::kHotkeyStop, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F') != FALSE;
        if (!hotkeyStopOk) engine.Log(L"Ctrl+Alt+F is taken by another app: fullscreen is off until it's free");
        RegisterHotKey(window.Hwnd(), Presenter::kHotkeyMode, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'M');
        RegisterHotKey(window.Hwnd(), Presenter::kHotkeySnapshot, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');

        bool wasLive = false;
        auto isDeviceLost = [](HRESULT hr) {
            return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG ||
                   hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
        };
        auto onDeviceLost = [&](HRESULT hr) {
            // The GPU was reset (driver update, crash, display change). Everything on the GPU is gone: take the
            // fullscreen picture down at once (it must never stay frozen over the game) and restart cleanly.
            HRESULT reason = device->GetDeviceRemovedReason();
            wchar_t text[160];
            swprintf_s(text, L"GPU reset (0x%08X, reason 0x%08X): restarting FrameForge", unsigned(hr), unsigned(reason));
            engine.Log(text);
            restartFullscreen = overlay != nullptr;
            overlay.reset();
            restartAfterExit = true;
        };
        // Windows' multimedia scheduler gives this thread game priority, so a busy PC can't make it miss the
        // moment just before a refresh (late latch) as easily.
        DWORD mmTask = 0;
        HANDLE mm = AvSetMmThreadCharacteristicsW(L"Games", &mmTask);
        struct MmRevert { HANDLE h; ~MmRevert() { if (h) AvRevertMmThreadCharacteristics(h); } } mmRevert{mm};
        winrt::handle latchTimer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                        TIMER_ALL_ACCESS)};
        // How long before the refresh to draw. Starts at latchMs; grows when frames miss their refresh (busy
        // GPU or CPU), shrinks again after 5 quiet seconds, never below 1.5 ms.
        double latchMargin = latchMs;
        int quietSeconds = 0;
        for (;;) {
            // Wait until the screen can take a frame (or a message arrives), then capture and draw from the newest
            // frame: drawing just in time instead of queueing one frame ahead keeps the delay down.
            Presenter* target = overlay ? overlay.get()
                                : (slotVisible && engine.Live() && !IsIconic(window.Hwnd())) ? preview.get() : nullptr;
            auto pump = [&] {  // false = quit
                MSG msg;
                bool quit = false;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) quit = true;
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                return !quit;
            };
            const bool waits = target && target->FrameWaitable() && !legacyLoop;
            if (waits && !target->SlotHeld()) {
                HANDLE wh = target->FrameWaitable();
                DWORD r = MsgWaitForMultipleObjectsEx(1, &wh, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (r != WAIT_OBJECT_0) {  // messages first (the slot stays signalled), or no slot within 100 ms
                    if (!pump()) break;    // (screen off / locked): don't draw without a slot
                    if (restartAfterExit) break;
                    continue;
                }
                target->SetSlotHeld();
            }
            if (waits) {
                // Late latch: the slot opened at a refresh, but whatever is drawn now only shows at the next one.
                // Sleep until just before it, so the capture and the fade time are as fresh as possible.
                int64_t next = target->NextRefreshQpc();
                target->SetTargetRefresh(next);
                if (latchMs > 0 && latchTimer && next > 0) {
                    LARGE_INTEGER now, qf;
                    QueryPerformanceCounter(&now);
                    QueryPerformanceFrequency(&qf);
                    int64_t wake = next - int64_t(latchMargin * qf.QuadPart / 1000);
                    int64_t period = int64_t(qf.QuadPart / std::max(1.0, target->RefreshHz()));
                    if (wake > now.QuadPart && wake - now.QuadPart < period) {
                        LARGE_INTEGER due;
                        due.QuadPart = -std::max<int64_t>(1, (wake - now.QuadPart) * 10'000'000 / qf.QuadPart);
                        if (SetWaitableTimer(latchTimer.get(), &due, 0, nullptr, nullptr, FALSE))
                            WaitForSingleObject(latchTimer.get(), 10);
                    }
                }
            }
            if (!pump() || restartAfterExit) break;
            // A message just now may have switched where the picture goes (fullscreen on/off): that presenter
            // hasn't got its frame slot yet, so go round again and wait for it.
            {
                Presenter* now = overlay ? overlay.get()
                                 : (slotVisible && engine.Live() && !IsIconic(window.Hwnd())) ? preview.get() : nullptr;
                if (now != target && now && now->FrameWaitable() && !legacyLoop && !now->SlotHeld()) continue;
            }
            // Fullscreen must never hide what Cam is doing: leave it if the stream is minimized, or if another app
            // stays in front for more than 1.5 s (Alt+Tab to Discord would otherwise sit under the picture).
            if (overlay && engine.Source()) {
                HWND fg = GetForegroundWindow();
                DWORD fgPid = 0, srcPid = 0;
                if (fg) GetWindowThreadProcessId(fg, &fgPid);
                GetWindowThreadProcessId(engine.Source(), &srcPid);
                const bool ours = !fg || fg == engine.Source() || fg == window.Hwnd() || fg == overlay->Hwnd() ||
                                  fgPid == srcPid || fgPid == GetCurrentProcessId();
                if (IsIconic(engine.Source())) {
                    leaveFullscreen(L"stream window minimized");
                    post(L"{\"type\":\"error\",\"text\":\"Fullscreen closed: the stream window was minimized.\"}");
                } else if (ours) {
                    awaySince = 0;
                } else if (!awaySince) {
                    awaySince = GetTickCount();
                } else if (GetTickCount() - awaySince > 1500) {
                    leaveFullscreen((L"another app in front: " + CleanTitle(fg)).c_str());
                    post(L"{\"type\":\"error\",\"text\":\"Fullscreen closed because another app came to the front.\"}");
                }
            }
            // Clicking FrameForge's window can take focus from the stream (Cam: "you click once and it stops,
            // Alt+Tab and it's okay"). While streaming (not on Settings, where typing needs focus), do that Alt+Tab
            // automatically: once the click is released, focus goes back to the stream.
            if ((window.GameMode() || overlay) && engine.Live() && !IsIconic(engine.Source())) {
                HWND fg = GetForegroundWindow();
                DWORD fgPid = 0;
                if (fg) GetWindowThreadProcessId(fg, &fgPid);
                const bool ours = fg && (fg == window.Hwnd() || GetAncestor(fg, GA_ROOTOWNER) == window.Hwnd() ||
                                         fgPid == GetCurrentProcessId());
                const bool buttonDown = (GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) |
                                         GetAsyncKeyState(VK_MBUTTON)) & 0x8000;
                if (ours && !buttonDown && SetForegroundWindow(engine.Source()))
                    engine.Log(L"Focus given back to the stream");
            }
            if (fsControls) {
                // Clicks and scrolls on the fullscreen picture go to the stream at the matching spot.
                const RECT mon = fsControls->Monitor();
                for (const FullscreenControls::Input& in : fsControls->TakeInput()) {
                    POINT c;
                    if (toStream(in.screen.x - mon.left, in.screen.y - mon.top, mon.right - mon.left, mon.bottom - mon.top, c))
                        toStreamInput(in.msg, c, in.wheel);
                    else if (GetForegroundWindow() != engine.Source())
                        SetForegroundWindow(engine.Source());  // a click on the black bars still brings the game back
                }
                fsControls->Update();
                if (fsControls->CloseRequested()) leaveFullscreen(L"X button");
            }
            // Diagnosis: when the stream stops being the focused window, log what took focus (Xbox pauses or
            // leaves its own fullscreen when the stream loses focus).
            if (engine.Live()) {
                static bool sourceHadFocus = false;
                HWND fg = GetForegroundWindow();
                const bool has = fg == engine.Source();
                if (sourceHadFocus && !has) {
                    wchar_t cls[64] = {};
                    if (fg) GetClassNameW(fg, cls, 64);
                    engine.Log(L"Stream lost focus to: " + (fg ? CleanTitle(fg) : std::wstring(L"(nothing)")) + L" [" + cls + L"]" +
                               (overlay ? L" (fullscreen on)" : L""));
                }
                sourceHadFocus = has;
            }
            // Finished PC check: show it (and log it for diagnosis).
            if (checksJob.valid() && checksJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                std::wstring list;
                for (const SystemCheck& c : checksJob.get()) {
                    engine.Log(L"PC check: " + c.name + L" [" + c.state + L"] " + c.text);
                    list += (list.empty() ? L"" : L",") + std::wstring(L"{\"name\":\"") + Esc(c.name) + L"\",\"state\":\"" +
                            c.state + L"\",\"text\":\"" + Esc(c.text) + L"\",\"fix\":\"" + c.fix + L"\"}";
                }
                post(L"{\"type\":\"checks\",\"items\":[" + list + L"]}");
                if (checksAgain) {
                    checksAgain = false;
                    onMessage(L"{\"type\":\"checks\"}");
                }
            }
            if (!window.Error().empty()) {
                MessageBoxW(window.Hwnd(), (window.Error() + L"\nFrameForge needs Microsoft Edge WebView2.").c_str(),
                            L"FrameForge", MB_ICONERROR);
                break;
            }

            try {
            engine.Step();
            if (engine.Live() != wasLive) {  // source picked, lost or closed
                wasLive = engine.Live();
                if (!wasLive) leaveFullscreen(L"stream closed");
                sendSource();
            }
            // While streaming (and not typing in Settings), FrameForge stays on top without taking focus,
            // and the stream keeps the keyboard and controller.
            bool wantGameMode = engine.Live() && page != L"settings" && !overlay;
            if (wantGameMode != window.GameMode()) {
                window.SetGameMode(wantGameMode);
                if (wantGameMode) SetForegroundWindow(engine.Source());
            }

            bool presented = false;
            HRESULT presentResult = S_OK;
            double fps = std::max(1.0, engine.Config().targetFps);
            // Present at the screen's full rate, so each real frame (or the start of its fade) goes up on the very
            // next refresh after its paced time: 240 Hz gives 4.2 ms steps instead of 16.7. In-between frames are
            // still made at the chosen output rate (timed, not counted per present).
            auto syncFor = [&](Presenter& p) {
                if (!legacyLoop) return 1u;
                return UINT(std::clamp(std::lround(p.RefreshHz() / fps), 1L, 4L));
            };
            Presenter* shown = nullptr;
            if (overlay) {
                UINT sync = syncFor(*overlay);
                engine.Render(*overlay, double(overlay->RefreshHz()) / sync);
                if (statsOverlay) overlay->DrawText(overlayText);
                presentResult = overlay->Present(sync);
                presented = true;
                shown = overlay.get();
            } else if (slotVisible && engine.Live() && !IsIconic(window.Hwnd())) {
                UINT w = UINT(slot.right - slot.left), h = UINT(slot.bottom - slot.top);
                if (!preview) preview = std::make_unique<Presenter>(device.get(), MonitorFromWindow(window.Hwnd(), MONITOR_DEFAULTTONEAREST), w, h);
                else preview->Resize(w, h);
                UINT sync = syncFor(*preview);
                engine.Render(*preview, double(preview->RefreshHz()) / sync, split ? splitX : -1);
                presentResult = preview->Present(sync);
                window.ShowPreview(preview->SwapChain(), slot, 17.0f * dpr);
                presented = true;
                shown = preview.get();
            } else {
                window.HidePreview();
            }
            if (isDeviceLost(presentResult)) {
                onDeviceLost(presentResult);
                break;
            }
            if (!presented) DwmFlush();  // nothing drawn: wait for the next screen refresh instead of spinning

            // Once a second: late-latch misses (and the margin that follows from them) for the log line.
            static DWORD lastSecond = 0;
            if (GetTickCount() - lastSecond >= 1000) {
                lastSecond = GetTickCount();
                // A GPU reset while nothing is being drawn shows up only here.
                if (HRESULT reason = device->GetDeviceRemovedReason(); FAILED(reason)) {
                    onDeviceLost(reason);
                    break;
                }
                // The refresh rate can change (display settings, the app window moved to another monitor).
                if (overlay) overlay->UpdateRefresh(nullptr);
                if (preview) preview->UpdateRefresh(MonitorFromWindow(window.Hwnd(), MONITOR_DEFAULTTONEAREST));
                if (shown && latchMs > 0) {
                    Presenter::Misses m = shown->TakeMisses();
                    if (m.checked >= 30) {
                        if (m.late * 50 > m.checked) {  // more than 2% of frames late
                            latchMargin = std::min(latchMargin + 0.5, 3.5);
                            quietSeconds = 0;
                        } else if (m.late == 0 && ++quietSeconds >= 5) {
                            latchMargin = std::max(latchMargin - 0.25, std::min(latchMs, 1.5));
                            quietSeconds = 0;
                        }
                    }
                    wchar_t note[128];
                    swprintf_s(note, L"late draws %d of %d (latch %.2f ms, avg %.2f refreshes after target)", m.late,
                               m.checked, latchMargin, m.checked ? m.offsetSum / m.checked : 0.0);
                    engine.SetLoopNote(note);
                }
            }

            Stats s;
            if (engine.TakeStats(s, shown)) {
                wchar_t json[600];
                std::wstring delay = s.delayMs < 0 ? L"null" : std::to_wstring(s.delayMs);
                swprintf_s(json,
                           L"{\"type\":\"stats\",\"capture\":%.2f,\"unique\":%.2f,\"repeats\":%.1f,\"output\":%.2f,"
                           L"\"between\":%.2f,\"gpu\":%.2f,\"noMatch\":%s,\"delay\":%s,\"live\":%s}",
                           s.capture, s.unique, s.repeatsPct, s.output, s.between, s.gpuMs,
                           s.noMatchPct < 0 ? L"null" : std::to_wstring(s.noMatchPct).c_str(), delay.c_str(),
                           engine.Live() ? L"true" : L"false");
                post(json);
                wchar_t text[200];
                swprintf_s(text, L"%.0f fps out  \u00B7  %.0f unique  \u00B7  %s  \u00B7  delay %.0f ms", s.output, s.unique,
                           engine.Config().mode == Mode::Fast ? L"Fast" : engine.Config().mode == Mode::Blend ? L"Blend" : L"Off",
                           std::max(0.0, s.delayMs));
                overlayText = text;
            }
            } catch (winrt::hresult_error const& e) {
                if (isDeviceLost(e.code())) {
                    onDeviceLost(e.code());
                    break;
                }
                // Anything else (e.g. the source window vanished mid-capture): drop the source, keep the app.
                engine.Log(L"Frame loop error: " + std::wstring(e.message()));
                leaveFullscreen(L"error");
                engine.ClearSource();
                post(L"{\"type\":\"error\",\"text\":\"Capture stopped: " + Esc(std::wstring(e.message())) + L"\"}");
            } catch (std::exception const& e) {
                std::string w = e.what();
                engine.Log(L"Frame loop error: " + std::wstring(w.begin(), w.end()));
                leaveFullscreen(L"error");
                engine.ClearSource();
            }
        }
        overlay.reset();
        preview.reset();
    } catch (winrt::hresult_error const& e) {
        MessageBoxW(nullptr, (L"FrameForge stopped: " + std::wstring(e.message())).c_str(), L"FrameForge", MB_ICONERROR);
        return 1;
    } catch (std::exception const& e) {
        std::string w = e.what();
        MessageBoxW(nullptr, (L"FrameForge stopped: " + std::wstring(w.begin(), w.end())).c_str(), L"FrameForge", MB_ICONERROR);
        return 1;
    }
    // Resets "in a row" only: a reset after more than a minute of running starts the count again.
    if (GetTickCount64() - startedAt > 60'000) restartCount = 0;
    if (restartAfterExit && restartCount >= 2) {
        // The GPU keeps failing: restarting again would only loop.
        MessageBoxW(nullptr,
                    L"The graphics driver reset several times in a row, so FrameForge stopped instead of restarting "
                    L"again.\nRestart the PC or update the NVIDIA driver, then open FrameForge.",
                    L"FrameForge", MB_ICONERROR);
    } else if (restartAfterExit) {
        // After a GPU reset: start a fresh FrameForge (counting restarts in a row, back to fullscreen if it was).
        wchar_t path[MAX_PATH];
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring cmd = std::wstring(GetCommandLineW()) + L" --restarted " + std::to_wstring(restartCount + 1) +
                           (restartFullscreen ? L" --fullscreen 1" : L"");
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(path, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    return 0;
}
