// FrameForge: capture one window, drop repeated frames, and generate in-between frames.
//   FrameForge.exe [--window "title text"] [--windowed] [--seconds N] [--fps 60]
//                  [--mode fast|blend]       fast = motion-compensated (default), blend = plain cross-fade
//                  [--search 128]            how far to look for motion, in pixels
//                  [--dup-threshold 0.3]     a repeat changes less than this x a typical new frame
//                  [--crop L,T,R,B]          extra pixels to cut from each side
//                  [--dump DIR]              after 3 s, save sample frames to DIR (testing)
//                  [--truth]                 accuracy test: rebuild each middle frame from its neighbours
//                                            and compare it with the real one (needs a steady-motion clip)
// Esc in the output window quits.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <string>

#include "capture/window_capture.h"
#include "detect/duplicate_detector.h"
#include "interp/fast/fast_interp.h"
#include "interp/frame_history.h"
#include "present/presenter.h"

static std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = wchar_t(towlower(c));
    return s;
}

static HWND PickWindow(const std::wstring& filter) {
    std::vector<std::wstring> skipped;
    auto windows = ListCapturableWindows(&skipped);

    // Record what was listed and what was left out (and why), next to the exe, for troubleshooting.
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring logPath = exePath;
    logPath = logPath.substr(0, logPath.find_last_of(L'\\') + 1) + L"windows.log";
    FILE* log = nullptr;
    if (_wfopen_s(&log, logPath.c_str(), L"w, ccs=UTF-8") == 0 && log) {
        fwprintf(log, L"Listed:\n");
        for (auto& w : windows) fwprintf(log, L"  %s\n", w.title.c_str());
        fwprintf(log, L"Left out:\n");
        for (auto& s : skipped) fwprintf(log, L"  %s\n", s.c_str());
        fclose(log);
    }
    if (!filter.empty()) {
        for (auto& w : windows)
            if (Lower(w.title).find(Lower(filter)) != std::wstring::npos) {
                wprintf(L"Capturing: %s\n", w.title.c_str());
                return w.hwnd;
            }
        wprintf(L"No window title contains \"%s\".\n", filter.c_str());
        return nullptr;
    }
    wprintf(L"Pick a window to capture:\n");
    for (size_t i = 0; i < windows.size(); ++i) wprintf(L"  %2zu  %s\n", i + 1, windows[i].title.c_str());
    wprintf(L"(Don't see your game? Its window can't be minimized.)\n");
    wprintf(L"Type its number and press Enter.\n");
    wprintf(L"Or just press Enter, then click your game window.\n> ");
    fflush(stdout);
    std::wstring line;
    if (!std::getline(std::wcin, line)) return nullptr;

    if (line.find_first_not_of(L" \t") == std::wstring::npos) {
        // Click-to-pick: wait for the focus to move from this console to another window.
        HWND console = GetForegroundWindow();
        wprintf(L"Click your game window now (waiting 20 seconds)...\n");
        fflush(stdout);
        for (int i = 0; i < 200; ++i) {
            Sleep(100);
            HWND f = GetForegroundWindow();
            if (f && f != console) {
                HWND root = GetAncestor(f, GA_ROOT);
                wprintf(L"Capturing: %s\n", CleanTitle(root).c_str());
                return root;
            }
        }
        wprintf(L"No window was clicked.\n");
        return nullptr;
    }
    int n = _wtoi(line.c_str());
    if (n < 1 || n > int(windows.size())) {
        wprintf(L"That number isn't in the list.\n");
        return nullptr;
    }
    wprintf(L"Capturing: %s\n", windows[n - 1].title.c_str());
    return windows[n - 1].hwnd;
}

// When opened by double-click, the console closes the moment we exit. Keep it open so errors can be read.
static int ExitWithPause(int code) {
    DWORD ids[4];
    if (GetConsoleProcessList(ids, 4) <= 1) {
        wprintf(L"\nPress Enter to close.");
        fflush(stdout);
        std::wstring ignored;
        std::getline(std::wcin, ignored);
    }
    return code;
}

// QueryPerformanceCounter in 100 ns units (the clock capture timestamps use), without overflow.
static int64_t Now100ns(int64_t freq) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (t.QuadPart / freq) * 10'000'000 + (t.QuadPart % freq) * 10'000'000 / freq;
}

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_U16TEXT);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring filter, dumpDir;
    RECT crop{};
    bool windowed = false, truth = false;
    enum { kFast, kBlend, kOff };  // Off = real frames only, for comparing
    const wchar_t* kModeNames[] = {L"Fast", L"Blend", L"Off (real frames only)"};
    int mode = kFast;
    double seconds = 0, targetFps = 60, repeatFactor = 0.3;
    int search = 128;
    float ghost = 0;  // --ghost: Smart Blend strength for the --truth blend test
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--window" && i + 1 < argc) filter = argv[++i];
        else if (a == L"--windowed") windowed = true;
        else if (a == L"--seconds" && i + 1 < argc) seconds = _wtof(argv[++i]);
        else if (a == L"--fps" && i + 1 < argc) targetFps = _wtof(argv[++i]);
        else if (a == L"--dup-threshold" && i + 1 < argc) repeatFactor = _wtof(argv[++i]);
        else if (a == L"--dump" && i + 1 < argc) dumpDir = argv[++i];
        else if (a == L"--mode" && i + 1 < argc) {
            std::wstring m = Lower(argv[++i]);
            mode = m == L"blend" ? kBlend : m == L"off" ? kOff : kFast;
        }
        else if (a == L"--search" && i + 1 < argc) search = std::clamp(_wtoi(argv[++i]), 16, 512);
        else if (a == L"--truth") truth = true;
        else if (a == L"--ghost" && i + 1 < argc) ghost = float(std::clamp(_wtof(argv[++i]), 0.0, 1.0));
        else if (a == L"--crop" && i + 1 < argc)
            swscanf_s(argv[++i], L"%ld,%ld,%ld,%ld", &crop.left, &crop.top, &crop.right, &crop.bottom);
    }

    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        if (!winrt::Windows::Graphics::Capture::GraphicsCaptureSession::IsSupported()) {
            wprintf(L"Windows Graphics Capture isn't supported on this PC.\n");
            return ExitWithPause(1);
        }
        HWND target = PickWindow(filter);
        if (!target) return ExitWithPause(1);

        winrt::com_ptr<ID3D11Device> device;
        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
                                               device.put(), nullptr, nullptr));

        WindowCapture capture(device.get(), target);
        Presenter output(device.get(), MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST), windowed);
        DuplicateDetector detector(device.get());
        FrameHistory history(device.get());
        FastInterpolator live(device.get(), search);   // drives what's on screen
        FastInterpolator tester(device.get(), search); // --truth only
    tester.SetGhostReduction(ghost);

        // Pace output by presenting every Nth monitor refresh (e.g. 240 Hz / 4 = 60 fps).
        const double refresh = output.RefreshHz();
        const UINT syncInterval = UINT(std::clamp(std::lround(refresh / std::max(1.0, targetFps)), 1L, 4L));
        const double outputHz = refresh / syncInterval;
        // Session log next to the exe, so the numbers survive closing FrameForge.
        std::wstring exeDir;
        {
            wchar_t p[MAX_PATH];
            GetModuleFileNameW(nullptr, p, MAX_PATH);
            exeDir = p;
            exeDir = exeDir.substr(0, exeDir.find_last_of(L'\\') + 1);
        }
        FILE* session = nullptr;
        _wfopen_s(&session, (exeDir + L"session.log").c_str(), L"w, ccs=UTF-8");
        auto say = [&](const wchar_t* text) {
            wprintf(L"%s\n", text);
            fflush(stdout);
            if (session) {
                fwprintf(session, L"%s\n", text);
                fflush(session);
            }
        };

        wchar_t info[300];
        swprintf_s(info, L"Source: %s\nMonitor %.2f Hz, output %.1f fps (every %u refresh), mode %s, search +-%d px, "
                         L"repeat factor %.2f",
                   CleanTitle(target).c_str(), refresh, outputHz, syncInterval, kModeNames[mode], search, repeatFactor);
        say(info);
        say(output.HotkeyOk() ? L"Running. Ctrl+Alt+F = stop, Ctrl+Alt+M = switch mode, Ctrl+Alt+S = save snapshot."
                              : L"Running. Ctrl+Alt+F is taken by another app; close this window to stop.");
        // The picker console had focus; give it back to the stream so the controller keeps working.
        if (!windowed) {
            SetForegroundWindow(target);
            Sleep(300);  // focus changes land a moment later
            if (GetForegroundWindow() != target)
                wprintf(L"Click your stream window once so it gets the controller back.\n");
        }
        fflush(stdout);

        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        const int64_t freq = f.QuadPart;
        const int64_t start = Now100ns(freq);
        int64_t statsStart = start;
        int captured = 0, unique = 0, presented = 0, blended = 0, truthCount = 0;
        double truthFast = 0, truthBlend = 0;
        bool dumpedBlend = false, dumpedClean = false, dumpedTruth = false;
        float minUnique = 1, maxRepeat = 0;  // detector results, to see how well new and repeated frames separate

        while (output.PumpMessages() && !capture.Closed()) {
            output.WaitReady(100);  // draw just in time for the screen, from the newest capture
            int fresh = capture.Poll();
            RECT source = capture.SourceRect();
            source.left += crop.left;
            source.top += crop.top;
            source.right -= crop.right;
            source.bottom -= crop.bottom;
            if (source.right <= source.left || source.bottom <= source.top) source = capture.SourceRect();
            const SIZE texSize = history.TextureSize();
            const bool dumpTime = !dumpDir.empty() && Now100ns(freq) - start > 30'000'000;

            if (fresh > 0) {
                captured += fresh;
                FrameHistory::PushInfo pinfo;
                if (history.Push(capture.Texture(), capture.View(), capture.LastFrameTime100ns(), source,
                                 detector, float(repeatFactor), &pinfo)) {
                    ++unique;
                    minUnique = std::min(minUnique, pinfo.meanAbs);
                    if (mode == kFast && history.UniqueCount() >= 2)
                        live.EstimateFlow(history.Previous(), history.Current(), source, history.TextureSize());

                    // Accuracy test: rebuild the middle of the last three frames from the outer two.
                    if (truth && history.UniqueCount() >= 3) {
                        SIZE ts = history.TextureSize();
                        tester.EstimateFlow(history.Older(), history.Current(), source, ts);
                        auto* rebuilt = tester.Interpolate(history.Older(), history.Current(), 0.5f, source, ts, true);
                        truthFast += detector.Compare(rebuilt, history.Previous(), source).meanAbs;
                        if (dumpTime && !dumpedTruth) output.SaveView(rebuilt, dumpDir + L"\\truth-fast.bmp");
                        rebuilt = tester.Interpolate(history.Older(), history.Current(), 0.5f, source, ts, false);
                        truthBlend += detector.Compare(rebuilt, history.Previous(), source).meanAbs;
                        if (dumpTime && !dumpedTruth) {
                            output.SaveView(rebuilt, dumpDir + L"\\truth-blend.bmp");
                            output.SaveView(history.Previous(), dumpDir + L"\\truth-real.bmp");
                            dumpedTruth = true;
                        }
                        ++truthCount;
                    }
                } else {
                    maxRepeat = std::max(maxRepeat, pinfo.meanAbs);
                }
            }

            if (output.TakeHotkey(Presenter::kHotkeyMode)) {
                mode = (mode + 1) % 3;
                if (mode == kFast && history.UniqueCount() >= 2)
                    live.EstimateFlow(history.Previous(), history.Current(), source, texSize);
                wchar_t m[80];
                swprintf_s(m, L"Mode: %s", kModeNames[mode]);
                say(m);
            }
            if (output.TakeHotkey(Presenter::kHotkeySnapshot) && history.UniqueCount() >= 2) {
                // Save the two real frames and both kinds of in-between frame, to see where smearing comes from.
                SYSTEMTIME st;
                GetLocalTime(&st);
                wchar_t stamp[40];
                swprintf_s(stamp, L"%02d%02d%02d", st.wHour, st.wMinute, st.wSecond);
                std::wstring dir = exeDir + L"snapshots\\";
                CreateDirectoryW(dir.c_str(), nullptr);
                std::wstring base = dir + stamp;
                output.SaveView(history.Previous(), base + L"-1-real-before.bmp");
                output.SaveView(history.Current(), base + L"-4-real-after.bmp");
                live.EstimateFlow(history.Previous(), history.Current(), source, texSize);
                output.SaveView(live.Interpolate(history.Previous(), history.Current(), 0.5f, source, texSize, true),
                                base + L"-2-fast-middle.bmp");
                output.SaveView(live.Interpolate(history.Previous(), history.Current(), 0.5f, source, texSize, false),
                                base + L"-3-blend-middle.bmp");
                say((L"Snapshot saved: " + base + L"-*.bmp").c_str());
            }

            float alpha = history.NextAlpha(outputHz, outputHz, Now100ns(freq));
            if (mode == kOff || history.UniqueCount() < 2) {
                output.Draw(history.Current(), history.Current(), 1.0f, source, texSize);
            } else if (mode == kFast && alpha < 1.0f) {
                auto* mid = live.Interpolate(history.Previous(), history.Current(), alpha, source, texSize, true);
                output.Draw(mid, mid, 1.0f, source, texSize);
            } else {
                output.Draw(history.Previous(), history.Current(), alpha, source, texSize);
            }
            if (dumpTime) {
                bool blend = alpha < 1.0f;
                bool& done = blend ? dumpedBlend : dumpedClean;
                if (!done) {
                    output.SaveFrame(dumpDir + (blend ? L"\\output-between.bmp" : L"\\output-real.bmp"));
                    done = true;
                }
            }
            output.Present(syncInterval);
            ++presented;
            if (alpha < 1.0f && mode != kOff && history.UniqueCount() >= 2) ++blended;

            int64_t now = Now100ns(freq);
            if (now - statsStart >= 10'000'000) {
                double secs = (now - statsStart) / 1e7;
                wchar_t line[400];
                int n = swprintf_s(line,
                                   L"FrameForge | capture %.1f | unique %.1f | repeats %.0f%% | output %.1f fps (%.1f between) | "
                                   L"gap %.1f ms | change x255: new min %.2f, repeat max %.2f",
                                   captured / secs, unique / secs,
                                   captured ? 100.0 * (captured - unique) / captured : 0.0, presented / secs,
                                   blended / secs, history.IntervalMs(), minUnique * 255.0, maxRepeat * 255.0);
                if (mode == kFast) {
                    auto s = live.ReadFlowStats();
                    n += swprintf_s(line + n, 400 - n,
                                    L" | motion (%.2f, %.2f) px on %.0f%% of %d blocks, no match %.0f%% | GPU flow %.2f ms, between %.2f ms",
                                    s.vx, s.vy, s.share * 100.0, s.blocks, s.fallback * 100.0, live.FlowMs(), live.InterpMs());
                } else {
                    n += swprintf_s(line + n, 400 - n, L" | mode %s", kModeNames[mode]);
                }
                if (truth && truthCount)
                    swprintf_s(line + n, 400 - n, L" | truth error: fast %.2f, blend %.2f (x255)",
                               truthFast / truthCount * 255, truthBlend / truthCount * 255);
                output.SetTitle(line);
                say(line);
                statsStart = now;
                captured = unique = presented = blended = truthCount = 0;
                truthFast = truthBlend = 0;
                minUnique = 1;
                maxRepeat = 0;
            }
            if (seconds > 0 && now - start >= int64_t(seconds * 1e7)) break;
        }
        say((L"Stopped. These numbers are also saved in " + exeDir + L"session.log").c_str());
        if (session) fclose(session);
    } catch (winrt::hresult_error const& e) {
        wprintf(L"Error: %s (0x%08X)\n", e.message().c_str(), unsigned(e.code()));
        return ExitWithPause(1);
    } catch (std::exception const& e) {
        wprintf(L"Error: %hs\n", e.what());
        return ExitWithPause(1);
    }
    return ExitWithPause(0);
}
