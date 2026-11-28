#pragma once
// The frame pipeline for the app: capture -> drop repeats -> in-between frames -> draw. One source window at a time.
#include <windows.h>
#include <d3d11.h>
#include <cstdint>
#include <memory>
#include <string>
#include <winrt/base.h>

#include "capture/window_capture.h"
#include "detect/duplicate_detector.h"
#include "interp/fast/fast_interp.h"
#include "interp/frame_history.h"
#include "present/fsr1.h"
#include "present/presenter.h"

enum class Mode { Fast, Blend, Off };

struct Settings {
    Mode mode = Mode::Blend;  // Cam's pick on the real stream: fewer artifacts than Fast
    double targetFps = 60;
    int searchPixels = 128;
    double repeatFactor = 0.3;  // a frame is a repeat if it changed less than this x a typical new frame
    bool sharpen = true;        // AMD FSR 1 upscale + sharpen
    // 0 = no sharpening (upscale only) .. 1 = AMD's maximum, linear. 30%: on top of NVIDIA VSR (Chrome
    // fullscreen at screen size, so FSR only sharpens) more stacks two sharpeners.
    double sharpenAmount = 0.3;
    double fadeLength = 0.5;     // fade steps as a share of an even fade: 0.5 = real frame in full sooner (Quick)
    bool calmMotion = true;     // sharpen less in fast motion and on grainy spots (stream compression)
    bool deband = true;         // smooth compression banding (skies, smoke, dark gradients) before sharpening
    bool smoothPacing = true;    // show real frames at a steady interval (the stream delivers them unevenly)
    double ghostReduction = 0.6; // Smart Blend: 0 = plain cross-fade .. 1 = no double image in fast motion
    RECT crop{};  // extra pixels cut from each side
};

// Numbers measured over the last second.
struct Stats {
    double capture = 0, unique = 0, repeatsPct = 0, output = 0, between = 0;
    double gpuMs = 0, fsrMs = 0, noMatchPct = -1, intervalMs = 0;
    float newMin = 0, repeatMax = 0;            // average change (x255) of the calmest new frame / busiest repeat
    double spacingMs = 0, spacingJitterMs = 0;  // real frames on screen: average gap and its spread (std dev)
    double pacingWaitMs = 0;                    // average extra hold for even pacing
    // Measured delay: from a real frame's capture to the screen refresh that showed it in full
    // (Windows' present statistics). -1 = no measurement this second.
    double delayMs = -1, delayP95Ms = -1;
};

class Engine {
public:
    Engine(ID3D11Device* device, const std::wstring& logDir);

    bool SetSource(HWND window);  // false if Windows refused to capture it
    void ClearSource();
    HWND Source() const { return source_; }
    bool Live() const { return capture_ && !capture_->Closed(); }
    RECT Region() const { return region_; }  // drawn part of the captured texture (client area minus crop)
    RECT ClientInTexture() const { return capture_ ? capture_->SourceRect() : RECT{}; }  // window's client area

    Settings& Config() { return settings_; }
    void SetSearch(int pixels);
    void CycleMode();
    void SetMode(Mode m);

    // Takes any newly captured frames. Call once per loop.
    void Step();
    // Draws the next output frame (advances the in-between timing). gridHz: how often frames are presented.
    // splitX < 0 = no before/after split.
    void Render(Presenter& out, double gridHz, float splitX = -1);

    // True once a second, with the numbers for that second. `shown`: the presenter in use (for measured delay).
    bool TakeStats(Stats& s, Presenter* shown = nullptr);
    std::wstring Snapshot(Presenter& helper);  // saves frames for diagnosis; returns the file prefix
    void Log(const std::wstring& line);
    // Extra text for the per-second log line (the frame loop's own numbers: late-latch misses).
    void SetLoopNote(const std::wstring& note) { loopNote_ = note; }

private:
    winrt::com_ptr<ID3D11Device> device_;
    std::wstring logDir_;
    FILE* log_ = nullptr;
    FILE* frames_ = nullptr;
    double statsBase_ = 0;  // ms since start at the beginning of the current stats second
    Settings settings_;
    HWND source_ = nullptr;
    std::unique_ptr<WindowCapture> capture_;
    std::unique_ptr<FrameHistory> history_;
    std::unique_ptr<DuplicateDetector> detector_;
    std::unique_ptr<FastInterpolator> live_;
    std::unique_ptr<Fsr1> fsr_;
    std::string fsrError_;
    std::wstring loopNote_;

public:
    const std::string& FsrError() const { return fsrError_; }

private:
    RECT region_{};

    int64_t freq_ = 1, statsStart_ = 0;
    int captured_ = 0, unique_ = 0, presented_ = 0, between_ = 0;
    float minUnique_ = 1, maxRepeat_ = 0;
    int64_t lastRealShown_ = 0;
    int spacingN_ = 0, waitN_ = 0;
    double spacingSum_ = 0, spacingSq_ = 0, waitSum_ = 0;
    int lastShownUnique_ = -1;
    int64_t lastPictureKey_ = -1;
    int64_t sourceGen_ = 0;  // bumped per source, so frame numbers from different sources never match
    int64_t lastLook_ = -1, lookGen_ = 0;  // crop/ghost/mode/deband as last drawn, and a counter of changes
    void PushCaptured();  // which real frame was shown last, so repeats of it aren't counted as output
    float motion_ = 0;  // smoothed change of recent new frames (0..1), drives "calm in motion"

public:
    // The sharpening actually used right now (lower in fast motion when calmMotion is on).
    double SharpenNow() const;
};
