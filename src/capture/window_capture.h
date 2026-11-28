#pragma once
// Window listing and Windows Graphics Capture. Captured frames stay on the GPU.
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

struct WindowInfo {
    HWND hwnd;
    std::wstring title;
};

// Visible, titled, top-level windows that are worth offering for capture.
// If `skipped` is given, it receives "title -> reason" for each visible window that was left out.
std::vector<WindowInfo> ListCapturableWindows(std::vector<std::wstring>* skipped = nullptr);

// A window's title with odd Unicode spaces replaced by plain ones (safe to print in the console).
std::wstring CleanTitle(HWND h);

class WindowCapture {
public:
    WindowCapture(ID3D11Device* device, HWND target);
    ~WindowCapture();

    // Takes the frames that arrived since the last call; returns how many. With onFrame, each one in turn is
    // copied into the internal texture (Texture/View/LastFrameTime100ns) and onFrame is called; without it,
    // only the newest is kept.
    int Poll(const std::function<void()>& onFrame = nullptr);

    ID3D11Texture2D* Texture() const { return tex_.get(); }
    ID3D11ShaderResourceView* View() const { return srv_.get(); }
    RECT SourceRect() const { return source_; }  // the window's client area inside the texture (no title bar)
    SIZE TextureSize() const { return texSize_; }
    int64_t LastFrameTime100ns() const { return lastTime_; }  // same clock as QPC, in 100 ns units
    bool Closed() const { return closed_; }

private:
    void Take(const winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame& frame);

    HWND target_ = nullptr;
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice rtDevice_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
    winrt::event_token closedToken_{};
    winrt::Windows::Graphics::SizeInt32 poolSize_{};

    winrt::com_ptr<ID3D11Texture2D> tex_;
    winrt::com_ptr<ID3D11ShaderResourceView> srv_;
    SIZE texSize_{};
    RECT source_{};
    int64_t lastTime_ = 0;
    std::atomic<bool> closed_{false};
};
