#pragma once
// Keeps the last three unique frames and decides how far to blend between the newest two on each output frame.
#include <d3d11.h>
#include <algorithm>
#include <cstdint>
#include <winrt/base.h>

#include "detect/duplicate_detector.h"

class FrameHistory {
public:
    explicit FrameHistory(ID3D11Device* device) { device_.copy_from(device); device_->GetImmediateContext(context_.put()); }

    struct PushInfo {
        float meanAbs = 0;  // average colour change vs the last new frame (0..1)
        float changed = 0;  // share of pixels that changed a lot
        float typical = 0;  // typical share of changed pixels in recent frames (75th percentile)
        bool isNew = false;
        double gapMs = 0;   // time since the last new frame
    };

    // Offers a newly captured frame. Returns true if it's a new picture, false if it repeats the last one.
    // A frame is a repeat if its share of changed pixels is below repeatFactor x the typical recent share.
    bool Push(ID3D11Texture2D* tex, ID3D11ShaderResourceView* view, int64_t time100ns, const RECT& region,
              DuplicateDetector& detector, float repeatFactor, PushInfo* info = nullptr);

    // Blend amount for the next output frame: each unique frame's fade has N steps of one generated frame
    // (1000/genHz ms) with alpha 1/N, 2/N, ... 1, so it ends on the real frame. gridHz: how often frames are
    // presented (pacing moves frames on this grid). now100ns: same clock as the capture timestamps.
    // While the newest frame waits for its paced show time, the alpha is for the pair before
    // (Older -> Previous): check OnOlderPair().
    float NextAlpha(double gridHz, double genHz, int64_t now100ns);
    bool OnOlderPair() const { return olderPair_; }
    void SetPacing(bool on) { pacing_ = on; }    // Fade length as a share of the normal step (1 = even fade over the whole interval, 0.5 = done in half).
    void SetFadeLength(double f) { fade_ = std::clamp(f, 0.25, 1.0); }
    double LastWaitMs() const { return waitMs_; }  // how long the newest frame is held for even pacing
    // Capture time of the frame in each role (for measuring delay).
    int64_t CurrentTime() const { return times_[cur_]; }
    int64_t PreviousTime() const { return times_[(cur_ + 2) % 3]; }

    ID3D11ShaderResourceView* Current() const { return slots_[cur_].view.get(); }
    ID3D11ShaderResourceView* Previous() const { return slots_[(cur_ + 2) % 3].view.get(); }
    ID3D11ShaderResourceView* Older() const { return slots_[(cur_ + 1) % 3].view.get(); }
    int UniqueCount() const { return uniqueCount_; }  // frames held since the last reset (Older is valid at 3+)
    SIZE TextureSize() const { return size_; }
    double IntervalMs() const { return intervalMs_; }

private:
    struct Slot {
        winrt::com_ptr<ID3D11Texture2D> tex;
        winrt::com_ptr<ID3D11ShaderResourceView> view;
    };
    void Allocate(const D3D11_TEXTURE2D_DESC& desc);
    float TypicalChange() const;
    float RepeatLevel() const;

    static constexpr int kRecent = 16;
    static constexpr float kNoiseFloor = 0.0006f;  // about 0.15/255 average change: nothing really changed
    static constexpr float kMinChanged = 0.002f;   // 0.2% of pixels: below this a "due" frame is still a repeat

    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    Slot slots_[3];
    int cur_ = 0, uniqueCount_ = 0;
    SIZE size_{};
    int64_t lastTime_ = 0;
    double intervalMs_ = 1000.0 / 30;  // measured gap between unique frames
    float FadeAlpha(int64_t startAt, int steps, int64_t now100ns) const;

    int64_t times_[3] = {};          // capture time of each slot's frame
    int steps_ = 1, oldSteps_ = 1;
    bool olderPair_ = false, pacing_ = false, started_ = false;
    int64_t showAt_ = 0, lastShowAt_ = 0, startAt_ = 0, oldStartAt_ = 0;
    int64_t plannedAt_ = 0;          // the newest frame's place on the beat (0 = none: the beat restarts)
    double fade_ = 1.0;
    double waitMs_ = 0, minHoldMs_ = 0;
    int holdCount_ = 0;
    double gridMs_ = 1000.0 / 60;    // time between presented frames
    double genMs_ = 1000.0 / 60;     // time between generated (in-between) frames
    float gaps_[kRecent] = {};       // recent gaps between new frames
    int gapCount_ = 0;
    float recent_[kRecent] = {};
    int recentCount_ = 0;
    float repeats_[kRecent] = {};  // change of recent in-cadence repeats
    int repeatCount_ = 0;
};
