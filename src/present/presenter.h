#pragma once
// Draws captured frames to a flip-model swapchain, letterboxed to fit. Three kinds of target:
//   - fullscreen click-through overlay on a monitor (playing),
//   - a normal window on the right half of a monitor (testing),
//   - a swapchain with no window, shown by the app window through DirectComposition (the live preview).
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <cstdint>
#include <string>
#include <vector>
#include <winrt/base.h>

class Presenter {
public:
    // Overlay (windowed=false) or test window (windowed=true). With standalone=true (the command-line tool) the
    // window owns the global hotkeys and closing it quits; inside the app the app window does that.
    Presenter(ID3D11Device* device, HMONITOR monitor, bool windowed, bool standalone = true);
    // Preview: a swapchain for DirectComposition, no window of its own.
    Presenter(ID3D11Device* device, HMONITOR monitor, UINT width, UINT height);
    ~Presenter();

    bool PumpMessages();  // standalone only: false once the window is closed
    // Draws `source` (a rectangle of the texture) letterboxed, blending from `a` (alpha 0) to `b` (alpha 1).
    // With `raw` and 0 < splitX < 1, the part left of splitX shows `raw` instead (before/after view).
    void Draw(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float alpha, RECT source, SIZE texture,
              ID3D11ShaderResourceView* raw = nullptr, float splitX = -1);
    void DrawText(const std::wstring& text);  // small stats panel in the top-left corner (after Draw)
    // AMD FSR 1 for single-frame draws (a == b): upscale to the shown size and sharpen. nullptr = off.
    // frameKey identifies the picture (>= 0): FSR then runs once per real frame and is reused on repeats.
    // -1 = a one-off picture (in-between frame), always processed.
    void SetFsr(class Fsr1* fsr, float amount, int64_t frameKey = -1) {
        fsr_ = fsr; fsrAmount_ = amount; frameKey_ = frameKey;
    }
    // Returns the Present result (DXGI_ERROR_DEVICE_REMOVED / RESET mean the GPU was reset).
    HRESULT Present(UINT syncInterval);
    // Waits until the screen can take another frame (frame-latency waitable object), so a frame is drawn just
    // in time instead of queued behind the one on screen. Use before taking new captures.
    HANDLE FrameWaitable() const { return waitable_.get(); }
    void WaitReady(DWORD timeoutMs) { if (waitable_) WaitForSingleObjectEx(waitable_.get(), timeoutMs, TRUE); }
    // QPC time of the next screen refresh, predicted from the last one Windows reported (0 = unknown).
    int64_t NextRefreshQpc();

    // Measured delay, from a real frame's capture time to the screen refresh that showed it (Windows' own
    // present statistics). Call NoteShown(captureTime) before Present when a new real frame is drawn.
    void NoteShown(int64_t captureTime100ns) { noteCapture_ = captureTime100ns; }
    struct Latency { double avgMs = 0, p95Ms = 0; int samples = 0; };
    Latency TakeLatency();  // since the last call
    void Resize(UINT width, UINT height);  // preview only
    IDXGISwapChain1* SwapChain() const { return swapchain_.get(); }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    HWND Hwnd() const { return hwnd_; }

    void SetTitle(const std::wstring& title);
    void SaveFrame(const std::wstring& bmpPath);  // writes what was just drawn (debug / testing)
    void SaveView(ID3D11ShaderResourceView* view, const std::wstring& bmpPath);
    void SaveTexture(ID3D11Texture2D* texture, const std::wstring& bmpPath);
    double RefreshHz() const { return refreshHz_; }  // exact (e.g. 59.94, 143.98)
    // Re-reads the refresh rate (it changes if the display mode changes; the preview also follows the app
    // window to another monitor). monitor: where the picture is now.
    void UpdateRefresh(HMONITOR monitor);
    // Frame slot: true after the waitable said the screen can take a frame, until the next Present. The loop
    // waits only when it doesn't hold one, so the count can't drift (which would queue an extra frame).
    bool SlotHeld() const { return slotHeld_; }
    void SetSlotHeld() { slotHeld_ = true; }
    // Late-latch check: the refresh this frame is meant for (QPC; 0 = none). Present then counts frames that
    // reached the screen later than that.
    void SetTargetRefresh(int64_t qpc) { targetQpc_ = qpc; }
    struct Misses { int late = 0, checked = 0; double offsetSum = 0; };  // offset: refreshes after the target
    Misses TakeMisses() { Misses m = misses_; misses_ = {}; return m; }
    bool HotkeyOk() const { return hotkeyOk_; }  // false if another app already uses Ctrl+Alt+F

    // Global hotkeys: Ctrl+Alt+F stops, Ctrl+Alt+M switches mode, Ctrl+Alt+S saves a snapshot.
    static constexpr int kHotkeyStop = 1, kHotkeyMode = 2, kHotkeySnapshot = 3;
    bool TakeHotkey(int id);  // true once per press of that hotkey

private:
    void InitPipeline();
    void CreateTargets();
    void DrawPart(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float alpha, RECT source, SIZE texture,
                  const D3D11_VIEWPORT& vp, LONG scissorLeft, LONG scissorRight);

    void CreateSwapchainCommon();
    void CollectLatency();

    HWND hwnd_ = nullptr;
    class Fsr1* fsr_ = nullptr;
    float fsrAmount_ = 0.5f;
    int64_t frameKey_ = -1;
    // FSR result for the last real frame, reused while it stays on screen.
    int64_t cachedKey_ = -1;
    float cachedAmount_ = -1;
    uint64_t cachedRuns_ = 0;
    SIZE cachedOut_{};
    ID3D11ShaderResourceView* cachedUp_ = nullptr;
    winrt::handle waitable_;
    // Latency: present number -> capture time of the real frame it first showed.
    struct PendingShow { UINT presentId; int64_t capture; UINT sync; };
    std::vector<PendingShow> pendingShows_;
    std::vector<double> latencySamples_;
    int64_t noteCapture_ = 0;
    int64_t qpcFreq_ = 1;
    bool standalone_ = true, hotkeyOk_ = false;
    double refreshHz_ = 60;
    HMONITOR monitor_ = nullptr;
    bool slotHeld_ = false;
    int64_t targetQpc_ = 0;
    struct PendingTarget { UINT presentId; int64_t qpc; };
    std::vector<PendingTarget> pendingTargets_;
    Misses misses_;
    double usualOffset_ = 1;  // refreshes between the target refresh and the one that shows the frame (normally 1)
    void SetupWindowSwapchain(bool windowed, bool standalone);
    UINT width_ = 0, height_ = 0;
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<IDXGISwapChain1> swapchain_;
    winrt::com_ptr<ID3D11RenderTargetView> rtv_;
    winrt::com_ptr<ID3D11VertexShader> vs_;
    winrt::com_ptr<ID3D11PixelShader> ps_;
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11Buffer> constants_;
    winrt::com_ptr<ID3D11RasterizerState> scissorState_;
    // Text (Direct2D), created on first use.
    winrt::com_ptr<ID2D1DeviceContext> d2d_;
    winrt::com_ptr<ID2D1Bitmap1> d2dTarget_;
    winrt::com_ptr<IDWriteTextFormat> textFormat_;
    winrt::com_ptr<ID2D1SolidColorBrush> textBrush_, panelBrush_;
};
