#include "interp/frame_history.h"

#include <algorithm>
#include <cmath>

void FrameHistory::Allocate(const D3D11_TEXTURE2D_DESC& desc) {
    for (auto& s : slots_) {
        s.view = nullptr;
        s.tex = nullptr;
        winrt::check_hresult(device_->CreateTexture2D(&desc, nullptr, s.tex.put()));
        winrt::check_hresult(device_->CreateShaderResourceView(s.tex.get(), nullptr, s.view.put()));
    }
    size_ = {LONG(desc.Width), LONG(desc.Height)};
}

float FrameHistory::TypicalChange() const {
    if (recentCount_ < 4) return 0;
    int n = std::min(recentCount_, kRecent);
    float v[kRecent];
    std::copy(recent_, recent_ + n, v);
    std::sort(v, v + n);
    return v[(n * 3) / 4];  // 75th percentile: in a 30-in-60 stream half the frames are repeats
}

float FrameHistory::RepeatLevel() const {
    if (repeatCount_ < 4) return 0;
    int n = std::min(repeatCount_, kRecent);
    float v[kRecent];
    std::copy(repeats_, repeats_ + n, v);
    std::sort(v, v + n);
    return v[n / 2];  // median change of recent repeats (compression noise)
}

bool FrameHistory::Push(ID3D11Texture2D* tex, ID3D11ShaderResourceView* view, int64_t time100ns, const RECT& region,
                        DuplicateDetector& detector, float repeatFactor, PushInfo* info) {
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    PushInfo local;
    PushInfo& out = info ? *info : local;
    // First frame, or the window changed size: start over with this frame in every slot.
    if (!slots_[0].tex || LONG(desc.Width) != size_.cx || LONG(desc.Height) != size_.cy) {
        Allocate(desc);
        for (auto& s : slots_) context_->CopyResource(s.tex.get(), tex);
        for (auto& t : times_) t = time100ns;
        lastTime_ = time100ns;
        steps_ = oldSteps_ = 1;
        uniqueCount_ = 1;
        recentCount_ = repeatCount_ = gapCount_ = holdCount_ = 0;
        started_ = false;
        showAt_ = lastShowAt_ = startAt_ = oldStartAt_ = plannedAt_ = 0;
        out = {1.0f, 1.0f, 0.0f, true, 0.0};
        return true;
    }

    // How different is this frame from the last new one? A real stream is compressed, so even repeated frames
    // differ a little everywhere. The share of pixels that changed a lot (more than compression noise) separates
    // them far better than the average change: in Cam's GTA log repeats were 0.2-2%, real frames 4.5-80%.
    auto r = detector.Compare(view, Current(), region);
    out.meanAbs = r.meanAbs;
    out.changed = r.changed;
    out.typical = TypicalChange();
    recent_[recentCount_ % kRecent] = r.changed;
    ++recentCount_;
    out.gapMs = (time100ns - lastTime_) / 10'000.0;
    out.isNew = r.meanAbs > kNoiseFloor && (out.typical <= 0 || r.changed >= repeatFactor * out.typical);
    // When the camera stops, real new frames suddenly change far less than during the pan, so the rule above
    // rejects them for a while (Cam's log: 200-300 ms freezes). Second rule: once a new frame is due, take any
    // frame that clearly changed more than repeats normally do.
    bool due = out.gapMs >= 0.8 * intervalMs_;
    if (!out.isNew && due && r.meanAbs > kNoiseFloor && r.changed > std::max(kMinChanged, 1.6f * RepeatLevel()))
        out.isNew = true;
    if (!out.isNew) {
        // Learn the repeat level only from in-cadence repeats (soon after a new frame), never from frames
        // that arrive when a new one is due: those may be real frames with little motion.
        if (!due) {
            repeats_[repeatCount_ % kRecent] = r.changed;
            ++repeatCount_;
        }
        return false;
    }

    // New picture: it takes the oldest slot and becomes the current frame.
    cur_ = (cur_ + 1) % 3;
    context_->CopyResource(slots_[cur_].tex.get(), tex);
    times_[cur_] = time100ns;
    ++uniqueCount_;

    // Gap between unique frames, from capture timestamps: the median of recent gaps, snapped to the stream's
    // usual cadence. A median ignores the odd missed or doubled frame, and gaps far shorter than the current
    // interval (a repeat taken for a new frame) are left out, so one mistake can't drag the timing down and
    // make further mistakes likelier. Kept within 12-50 ms: a missed frame must never stretch one motion over
    // 100+ ms (that is what smears).
    const double gap = out.gapMs;
    lastTime_ = time100ns;
    if (gap >= 8 && gap <= 60 && gap >= 0.6 * intervalMs_) {
        gaps_[gapCount_ % kRecent] = float(gap);
        ++gapCount_;
        int n = std::min(gapCount_, kRecent);
        float v[kRecent];
        std::copy(gaps_, gaps_ + n, v);
        std::sort(v, v + n);
        double median = v[n / 2];
        for (double cadence : {1000.0 / 30, 1000.0 / 60})
            if (std::abs(median - cadence) <= 0.15 * cadence) median = cadence;
        if (n >= 3) intervalMs_ = std::clamp(median, 12.0, 50.0);
    }

    // The fade that was running (towards the frame before) keeps going while this frame waits its turn.
    oldStartAt_ = started_ ? startAt_ : 0;  // 0: it never started; it starts when first drawn
    oldSteps_ = steps_;
    const int64_t pendingShowAt = started_ ? 0 : showAt_;  // the frame before is still waiting for its turn
    started_ = false;

    // Smooth pacing: the stream delivers real frames unevenly (Cam's log: 17, 50, 33 ms apart for a 30 fps game).
    // Show each one a steady interval after the previous one, or on arrival if it came late. Never hold a
    // frame longer than one interval.
    // The interval is a whole number of screen refreshes, counted from when the previous frame actually
    // started (or is due to start, if it's still waiting), so the beat can't drift against the refreshes.
    // When the interval is (within 0.5%) a whole number of refreshes (30 fps on 60/120/240 Hz), use exactly that.
    // Otherwise (144, 165, 75 Hz...) keep the stream's own interval: rounding it to whole refreshes would add
    // ~1-3 ms per frame until the beat broke (a hitch about every second). Each frame then goes up on the next
    // refresh after its time.
    const double slots = intervalMs_ / gridMs_;
    const double whole = std::max(1.0, std::round(slots));
    const int64_t interval = int64_t((std::abs(slots - whole) <= 0.005 * slots ? whole * gridMs_ : intervalMs_) * 10'000);
    const int64_t grid = int64_t(gridMs_ * 10'000);
    showAt_ = time100ns;
    plannedAt_ = 0;
    if (pacing_ && lastShowAt_ > 0) {
        int64_t steady = std::max(lastShowAt_, pendingShowAt) + interval;
        // If every one of the last 32 frames had to wait more than a refresh, the beat is later than it needs
        // to be: move it earlier by the whole refreshes that all of them waited, to win that delay back.
        // (Tried 2026-11-27: letting 10-20% of frames miss the beat didn't lower the average hold on the jitter
        // clip and made spacing less even, so every frame stays on the beat.)
        if (holdCount_ >= kRecent * 2) {
            if (minHoldMs_ > gridMs_) steady -= int64_t(std::floor(minHoldMs_ / gridMs_) * gridMs_ * 10'000);
            holdCount_ = 0;  // start a new window either way
        }
        if (steady > time100ns && steady - time100ns < interval - grid) {
            showAt_ = plannedAt_ = steady;  // early: hold it for the beat (never close to a whole interval)
        } else if (steady <= time100ns && time100ns - steady <= grid) {
            plannedAt_ = steady;  // a touch late: shown on arrival, but the beat stays where it was
        }
    }
    waitMs_ = (showAt_ - time100ns) / 10'000.0;
    minHoldMs_ = holdCount_ == 0 ? waitMs_ : std::min(minHoldMs_, waitMs_);
    ++holdCount_;
    return true;
}

// Fades go by time, not by how often this is called: a slow loop iteration can't stretch a fade.
// Whole refreshes are counted first (a fade starts just after one), then mapped to steps, so every step
// lasts the same number of refreshes: wake-up jitter can't make one step shorter than the next.
// fade_ < 1 shortens each step (the real frame arrives in full sooner, then stays longer).
float FrameHistory::FadeAlpha(int64_t startAt, int steps, int64_t now100ns) const {
    double r = std::floor((now100ns - startAt) / 1e4 / gridMs_ + 0.5);
    double k = std::floor(r * gridMs_ / (genMs_ * fade_) + 1e-6) + 1;
    return float(std::clamp(k, 1.0, double(steps)) / steps);
}

float FrameHistory::NextAlpha(double gridHz, double genHz, int64_t now100ns) {
    gridMs_ = 1000.0 / std::max(1.0, gridHz);
    genMs_ = 1000.0 / std::max(1.0, genHz);
    // The newest frame isn't due yet: finish the fade between the two frames before it (Older -> Previous).
    // Half a refresh of slack, since this runs just after a refresh, not exactly on it.
    olderPair_ = uniqueCount_ >= 2 && now100ns + int64_t(gridMs_ * 5'000) < showAt_;
    if (olderPair_) {
        if (oldStartAt_ == 0) oldStartAt_ = now100ns;
        return FadeAlpha(oldStartAt_, oldSteps_, now100ns);
    }
    if (!started_) {  // the newest frame's turn starts now; the next frame's steady show time counts from here
        started_ = true;
        startAt_ = now100ns;
        // Count the next beat from the planned time when there was one (within a refresh of now), so a frame
        // drawn a little late doesn't push every later frame later.
        lastShowAt_ = (plannedAt_ > 0 && std::abs(now100ns - plannedAt_) <= int64_t(gridMs_ * 10'000)) ? plannedAt_
                                                                                                  : now100ns;
        steps_ = std::max(1, int(std::lround(intervalMs_ / genMs_)));
    }
    return FadeAlpha(startAt_, steps_, now100ns);
}
