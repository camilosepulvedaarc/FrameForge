#include "engine.h"

#include <algorithm>
#include <cmath>
#include <share.h>

static int64_t Now100ns(int64_t freq) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (t.QuadPart / freq) * 10'000'000 + (t.QuadPart % freq) * 10'000'000 / freq;
}

Engine::Engine(ID3D11Device* device, const std::wstring& logDir) : logDir_(logDir) {
    device_.copy_from(device);
    detector_ = std::make_unique<DuplicateDetector>(device);
    live_ = std::make_unique<FastInterpolator>(device, settings_.searchPixels);
    try {
        fsr_ = std::make_unique<Fsr1>(device, logDir_ + L"shaders\\");
    } catch (std::exception const& e) {
        fsrError_ = e.what();  // app keeps working without sharpening
    }
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    freq_ = f.QuadPart;
    statsStart_ = Now100ns(freq_);
    // Shared, so the logs can be read while the app runs.
    log_ = _wfsopen((logDir_ + L"session.log").c_str(), L"w, ccs=UTF-8", _SH_DENYNO);
    // One line per captured frame, to check repeat detection on real streams.
    frames_ = _wfsopen((logDir_ + L"frames.csv").c_str(), L"w", _SH_DENYNO);
    if (frames_) fprintf(frames_, "time_ms,change_x255,typical_changed_pct,changed_pct,new,gap_ms,mode\n");
}

void Engine::Log(const std::wstring& line) {
    if (!log_) return;
    fwprintf(log_, L"%s\n", line.c_str());
    fflush(log_);
}

bool Engine::SetSource(HWND window) {
    // Start the new capture first: if Windows refuses it, the current source keeps running.
    std::unique_ptr<WindowCapture> next;
    try {
        next = std::make_unique<WindowCapture>(device_.get(), window);
    } catch (...) {
        return false;
    }
    ClearSource();
    capture_ = std::move(next);
    history_ = std::make_unique<FrameHistory>(device_.get());
    source_ = window;
    Log(L"Source: " + CleanTitle(window));
    return true;
}

void Engine::ClearSource() {
    capture_.reset();
    history_.reset();
    source_ = nullptr;
    // A new source starts counting frames from 1 again: forget what was shown, so nothing is skipped or reused.
    ++sourceGen_;
    lastShownUnique_ = -1;
    lastRealShown_ = 0;
    motion_ = 0;
}

void Engine::SetSearch(int pixels) {
    settings_.searchPixels = std::clamp(pixels, 16, 512);
    live_ = std::make_unique<FastInterpolator>(device_.get(), settings_.searchPixels);
    if (history_ && history_->UniqueCount() >= 2)
        live_->EstimateFlow(history_->Previous(), history_->Current(), region_, history_->TextureSize());
}

void Engine::CycleMode() { SetMode(Mode((int(settings_.mode) + 1) % 3)); }

void Engine::SetMode(Mode m) {
    settings_.mode = m;
    if (settings_.mode == Mode::Fast && history_ && history_->UniqueCount() >= 2)
        live_->EstimateFlow(history_->Previous(), history_->Current(), region_, history_->TextureSize());
}

void Engine::Step() {
    if (!capture_) return;
    if (capture_->Closed()) {  // the source window was closed
        Log(L"Source closed");
        ClearSource();
        return;
    }
    auto updateRegion = [&] {
        RECT r = capture_->SourceRect(), c = settings_.crop;
        RECT cropped{r.left + c.left, r.top + c.top, r.right - c.right, r.bottom - c.bottom};
        region_ = (cropped.right > cropped.left && cropped.bottom > cropped.top) ? cropped : r;
    };
    // Every captured frame is judged in arrival order with its own timestamp.
    capture_->Poll([&] {
        updateRegion();
        PushCaptured();
    });
    updateRegion();
}

void Engine::PushCaptured() {
    ++captured_;
    FrameHistory::PushInfo info;
    bool isNew = history_->Push(capture_->Texture(), capture_->View(), capture_->LastFrameTime100ns(), region_,
                                *detector_, float(settings_.repeatFactor), &info);
    if (isNew) {
        ++unique_;
        minUnique_ = std::min(minUnique_, info.meanAbs);
        motion_ += 0.3f * (info.meanAbs - motion_);
        ++waitN_;
        waitSum_ += history_->LastWaitMs();
        if (settings_.mode == Mode::Fast && history_->UniqueCount() >= 2)
            live_->EstimateFlow(history_->Previous(), history_->Current(), region_, history_->TextureSize());
    } else {
        maxRepeat_ = std::max(maxRepeat_, info.meanAbs);
    }
    if (frames_) {
        fprintf(frames_, "%.1f,%.3f,%.3f,%.4f,%d,%.1f,%d\n", (Now100ns(freq_) - statsStart_) / 1e4 + statsBase_,
                info.meanAbs * 255, info.typical * 100, info.changed * 100, isNew ? 1 : 0, info.gapMs, int(settings_.mode));
    }
}

void Engine::Render(Presenter& out, double gridHz, float splitX) {
    if (!history_ || history_->UniqueCount() < 1) {
        out.Draw(nullptr, nullptr, 1, RECT{}, SIZE{});
        return;
    }
    SIZE tex = history_->TextureSize();
    ID3D11ShaderResourceView* raw = splitX > 0 ? capture_->View() : nullptr;
    const int64_t now = Now100ns(freq_);
    history_->SetPacing(settings_.smoothPacing);
    history_->SetFadeLength(settings_.fadeLength);    // In-between frames are made at the chosen output rate; presenting may run faster (Off at 240 Hz).
    const double genHz = std::min(std::max(1.0, settings_.targetFps), gridHz);
    float alpha = history_->NextAlpha(gridHz, genHz, now);
    // One finished frame per output frame: a real frame or an in-between one (motion-based or a cross-fade).
    // While the newest frame waits for its paced show time, the pair before it (Older -> Previous) plays out.
    const int count = history_->UniqueCount();
    const bool waiting = history_->OnOlderPair();
    ID3D11ShaderResourceView* from = waiting ? history_->Older() : history_->Previous();
    ID3D11ShaderResourceView* to = waiting ? history_->Previous() : history_->Current();
    const int shownId = waiting ? count - 1 : count;  // which real frame `to` is
    const bool canFade = waiting ? count >= 3 : count >= 2;
    const bool between = settings_.mode != Mode::Off && canFade && alpha < 1.0f;
    ID3D11ShaderResourceView* frame = to;
    live_->SetGhostReduction(float(settings_.ghostReduction));
    if (between) {
        // Motion for Fast is estimated for the newest pair only; the older pair falls back to the cross-fade.
        frame = live_->Interpolate(from, to, alpha, region_, tex, settings_.mode == Mode::Fast && !waiting);
    }
    if (fsr_) {
        fsr_->SetDenoise(settings_.calmMotion);
        fsr_->SetMaskGhosts(between);  // in-between frames mark their double-image pixels in alpha
        fsr_->SetDeband(settings_.deband);
    }
    // Each picture (a real frame, or one step of a fade) is sharpened once and reused while it stays on screen
    // (presents run at the screen's full rate, so the same picture is presented several times).
    // The key also carries a counter bumped whenever the crop, ghost setting, mode or deband changes, so changing
    // them while the game is paused redraws the picture instead of reusing a stale one.
    const int step = between ? std::clamp(int(alpha * 64), 0, 62) : 63;
    const int64_t look = (int64_t(region_.left) << 48) ^ (int64_t(region_.top) << 32) ^ (int64_t(region_.right) << 16) ^
                         region_.bottom ^ (std::lround(settings_.ghostReduction * 100) << 20) ^
                         (int64_t(settings_.mode) << 28) ^ (settings_.deband ? (1ll << 30) : 0);
    if (look != lastLook_) {
        lastLook_ = look;
        ++lookGen_;
    }
    const int64_t frameKey = (sourceGen_ << 40) | (int64_t(lookGen_ & 0xFF) << 32) |
                             (int64_t(shownId & 0xFFFFFF) << 8) | (int64_t(step) << 1) | (settings_.calmMotion ? 1 : 0);
    out.SetFsr(settings_.sharpen ? fsr_.get() : nullptr, float(SharpenNow()), frameKey);
    out.Draw(frame, frame, 1.0f, region_, tex, raw, splitX);
    // "fps out" counts different pictures shown, not screen refreshes: a real frame counts once,
    // plus every in-between frame. (Off on a 30 fps game shows 30; a paused game shows 0.)
    // (Presents run at the screen's full rate, so the same picture is presented several times: count it once.)
    const int64_t pictureKey = frameKey >> 1;
    const bool newPicture = pictureKey != lastPictureKey_;
    lastPictureKey_ = pictureKey;
    if (between) {
        if (newPicture) {
            ++presented_;
            ++between_;
        }
    } else if (shownId != lastShownUnique_) {
        ++presented_;
        lastShownUnique_ = shownId;
        // Delay measurement: this present is the first to show this real frame in full.
        out.NoteShown(waiting ? history_->PreviousTime() : history_->CurrentTime());
        // Spacing between real frames on screen: the evenness that Smooth pacing is for.
        double gap = (now - lastRealShown_) / 1e4;
        if (lastRealShown_ > 0 && gap < 100) {
            ++spacingN_;
            spacingSum_ += gap;
            spacingSq_ += gap * gap;
        }
        lastRealShown_ = now;
    }
}

double Engine::SharpenNow() const {
    if (!settings_.calmMotion) return settings_.sharpenAmount;
    // Change per new frame (x255): ~1-3 calm scene, 15+ fast camera swing where the stream breaks into blocks.
    double busy = std::clamp((motion_ * 255.0 - 3.0) / 12.0, 0.0, 1.0);
    return settings_.sharpenAmount * (1.0 - 0.75 * busy);
}

bool Engine::TakeStats(Stats& s, Presenter* shown) {
    int64_t now = Now100ns(freq_);
    if (now - statsStart_ < 10'000'000) return false;
    double secs = (now - statsStart_) / 1e7;
    s = Stats{};
    s.capture = captured_ / secs;
    s.unique = unique_ / secs;
    s.repeatsPct = captured_ ? 100.0 * (captured_ - unique_) / captured_ : 0.0;
    s.output = presented_ / secs;
    s.between = between_ / secs;
    s.intervalMs = history_ ? history_->IntervalMs() : 0;
    s.newMin = unique_ ? minUnique_ * 255 : 0;
    s.repeatMax = maxRepeat_ * 255;
    s.gpuMs = settings_.mode == Mode::Fast ? live_->FlowMs() + live_->InterpMs() : 0;
    s.fsrMs = (settings_.sharpen && fsr_) ? fsr_->GpuMs() : 0;
    s.gpuMs += s.fsrMs;
    if (settings_.mode == Mode::Fast && history_ && history_->UniqueCount() >= 2)
        s.noMatchPct = live_->ReadFlowStats().fallback * 100;
    if (spacingN_ > 1) {
        s.spacingMs = spacingSum_ / spacingN_;
        s.spacingJitterMs = std::sqrt(std::max(0.0, spacingSq_ / spacingN_ - s.spacingMs * s.spacingMs));
    }
    s.pacingWaitMs = waitN_ ? waitSum_ / waitN_ : 0;
    if (shown) {
        Presenter::Latency l = shown->TakeLatency();
        if (l.samples > 0) {
            s.delayMs = l.avgMs;
            s.delayP95Ms = l.p95Ms;
        }
    }

    const wchar_t* modeName = settings_.mode == Mode::Fast ? L"Fast" : settings_.mode == Mode::Blend ? L"Blend" : L"Off";
    wchar_t line[640];
    swprintf_s(line,
               L"capture %.1f | unique %.1f | repeats %.0f%% | output %.1f fps (%.1f between) | gap %.1f ms | "
               L"change x255: new min %.2f, repeat max %.2f | mode %s | GPU %.2f ms (FSR %.2f) | no match %.0f%% | "
               L"sharpen %.0f%% | ghost cut %.0f%% | real frames on screen %.1f +- %.1f ms (pacing %s, hold %.1f ms) | "
               L"delay capture-to-screen %.1f ms (p95 %.1f)",
               s.capture, s.unique, s.repeatsPct, s.output, s.between, s.intervalMs, s.newMin, s.repeatMax,
               modeName, s.gpuMs, s.fsrMs, std::max(0.0, s.noMatchPct), settings_.sharpen ? SharpenNow() * 100 : 0.0,
               settings_.ghostReduction * 100, s.spacingMs, s.spacingJitterMs, settings_.smoothPacing ? L"on" : L"off",
               s.pacingWaitMs, s.delayMs, s.delayP95Ms);
    if (capture_) Log(loopNote_.empty() ? std::wstring(line) : std::wstring(line) + L" | " + loopNote_);
    if (frames_) fflush(frames_);

    statsBase_ += (now - statsStart_) / 1e4;
    statsStart_ = now;
    captured_ = unique_ = presented_ = between_ = 0;
    minUnique_ = 1;
    maxRepeat_ = 0;
    spacingN_ = waitN_ = 0;
    spacingSum_ = spacingSq_ = waitSum_ = 0;
    return true;
}

std::wstring Engine::Snapshot(Presenter& helper) {
    if (!history_ || history_->UniqueCount() < 2) return L"";
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[40];
    // Date and milliseconds too: two snapshots in the same second (or on another day) never overwrite each other.
    swprintf_s(stamp, L"%04d%02d%02d-%02d%02d%02d-%03d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds);
    std::wstring dir = logDir_ + L"snapshots\\";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring base = dir + stamp;
    SIZE tex = history_->TextureSize();
    helper.SaveView(history_->Previous(), base + L"-1-real-before.bmp");
    helper.SaveView(history_->Current(), base + L"-4-real-after.bmp");
    live_->EstimateFlow(history_->Previous(), history_->Current(), region_, tex);
    helper.SaveView(live_->Interpolate(history_->Previous(), history_->Current(), 0.5f, region_, tex, true),
                    base + L"-2-fast-middle.bmp");
    helper.SaveView(live_->Interpolate(history_->Previous(), history_->Current(), 0.5f, region_, tex, false),
                    base + L"-3-blend-middle.bmp");
    Log(L"Snapshot saved: " + base + L"-*.bmp");
    return base;
}
