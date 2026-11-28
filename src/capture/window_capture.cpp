#include "capture/window_capture.h"

#include <algorithm>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

std::wstring CleanTitle(HWND h) {
    wchar_t title[256] = {};
    GetWindowTextW(h, title, 256);
    // Some titles use special spaces (e.g. xbox.com's "Play XBOX" has a hair space and a thin space) that the
    // console drops whole lines over. Show and match them as plain spaces.
    for (wchar_t* c = title; *c; ++c)
        if (iswspace(*c) || (*c >= 0x2000 && *c <= 0x200F) || *c == 0x202F || *c == 0x205F || *c == 0x3000 || *c < 0x20)
            *c = L' ';
    return title;
}

struct EnumState {
    std::vector<WindowInfo>* out;
    std::vector<std::wstring>* skipped;
};

static BOOL CALLBACK AddWindow(HWND h, LPARAM lp) {
    auto* st = reinterpret_cast<EnumState*>(lp);
    if (!IsWindowVisible(h)) return TRUE;  // hidden windows aren't worth logging
    std::wstring title = CleanTitle(h);
    const wchar_t* reason = nullptr;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (title.empty()) reason = L"no title";
    else if (IsIconic(h)) reason = L"minimized";
    else if (GetAncestor(h, GA_ROOT) != h) reason = L"not top-level";
    else if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) reason = L"tool window";
    else if (h == GetConsoleWindow()) reason = L"this console";
    else if (cloaked) reason = L"cloaked (hidden by Windows)";
    else if (title == L"Program Manager") reason = L"desktop";
    if (reason) {
        if (st->skipped && !title.empty()) st->skipped->push_back(title + L"  ->  " + reason);
        return TRUE;
    }
    st->out->push_back({h, title});
    return TRUE;
}

std::vector<WindowInfo> ListCapturableWindows(std::vector<std::wstring>* skipped) {
    std::vector<WindowInfo> out;
    EnumState st{&out, skipped};
    EnumWindows(AddWindow, reinterpret_cast<LPARAM>(&st));
    return out;
}

WindowCapture::WindowCapture(ID3D11Device* device, HWND target) : target_(target) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());

    auto dxgiDevice = device_.as<IDXGIDevice>();
    winrt::com_ptr<::IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()));
    rtDevice_ = inspectable.as<wdx::Direct3D11::IDirect3DDevice>();

    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    winrt::check_hresult(interop->CreateForWindow(target, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                  winrt::put_abi(item_)));
    closedToken_ = item_.Closed([this](auto&&, auto&&) { closed_ = true; });

    poolSize_ = item_.Size();
    pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        rtDevice_, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize_);
    session_ = pool_.CreateCaptureSession(item_);
    // Newer Windows builds only; older ones throw, which is fine.
    try { session_.IsBorderRequired(false); } catch (...) {}
    try { session_.IsCursorCaptureEnabled(false); } catch (...) {}
    // Windows 11 24H2+: don't let Windows space out captures; take every frame the window shows.
    try { session_.MinUpdateInterval(std::chrono::milliseconds(1)); } catch (...) {}
    session_.StartCapture();
}

WindowCapture::~WindowCapture() {
    item_.Closed(closedToken_);
    session_.Close();
    pool_.Close();
}

int WindowCapture::Poll(const std::function<void()>& onFrame) {
    int count = 0;
    wgc::Direct3D11CaptureFrame newest{nullptr};
    for (;;) {
        auto frame = pool_.TryGetNextFrame();
        if (!frame) break;
        ++count;
        if (onFrame) {
            // Every frame in arrival order, each with its own timestamp: a real frame that arrived just before a
            // repeat (or another real frame) is neither lost nor stamped with the later frame's time.
            Take(frame);
            onFrame();
        }
        newest = frame;
    }
    if (!newest) return 0;
    if (!onFrame) Take(newest);
    // The window was resized: rebuild the pool so later frames match it.
    auto cs = newest.ContentSize();
    if (cs.Width != poolSize_.Width || cs.Height != poolSize_.Height) {
        poolSize_ = cs;
        pool_.Recreate(rtDevice_, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, poolSize_);
    }
    return count;
}

void WindowCapture::Take(const winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame& newest) {
    lastTime_ = newest.SystemRelativeTime().count();
    auto access = newest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    winrt::com_ptr<ID3D11Texture2D> src;
    winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), src.put_void()));

    D3D11_TEXTURE2D_DESC desc;
    src->GetDesc(&desc);
    if (!tex_ || LONG(desc.Width) != texSize_.cx || LONG(desc.Height) != texSize_.cy) {
        D3D11_TEXTURE2D_DESC td = desc;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = 0;
        td.MiscFlags = 0;
        srv_ = nullptr;
        tex_ = nullptr;
        winrt::check_hresult(device_->CreateTexture2D(&td, nullptr, tex_.put()));
        winrt::check_hresult(device_->CreateShaderResourceView(tex_.get(), nullptr, srv_.put()));
        texSize_ = {LONG(desc.Width), LONG(desc.Height)};
    }
    context_->CopyResource(tex_.get(), src.get());

    // The frame covers the whole window (title bar and borders included). Work out where the
    // client area sits inside it: the frame starts at DWM's visible window bounds.
    auto cs = newest.ContentSize();
    LONG cw = std::min<LONG>(cs.Width, texSize_.cx), ch = std::min<LONG>(cs.Height, texSize_.cy);
    source_ = {0, 0, cw, ch};
    RECT bounds, client;
    POINT origin{0, 0};
    if (SUCCEEDED(DwmGetWindowAttribute(target_, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        GetClientRect(target_, &client) && ClientToScreen(target_, &origin)) {
        LONG left = std::clamp<LONG>(origin.x - bounds.left, 0, cw);
        LONG top = std::clamp<LONG>(origin.y - bounds.top, 0, ch);
        RECT r{left, top, std::min<LONG>(left + client.right, cw), std::min<LONG>(top + client.bottom, ch)};
        if (r.right > r.left && r.bottom > r.top) source_ = r;
    }
}
