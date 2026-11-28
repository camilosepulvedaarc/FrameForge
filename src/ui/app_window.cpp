#include "ui/app_window.h"

#include <dwmapi.h>
#include <windowsx.h>
#include <wrl.h>
#include <stdexcept>

using Microsoft::WRL::Callback;

AppWindow::AppWindow(ID3D11Device* device, const std::wstring& uiFolder, const std::wstring& dataFolder,
                     MessageHandler onMessage, HotkeyHandler onHotkey)
    : uiFolder_(uiFolder), onMessage_(std::move(onMessage)), onHotkey_(std::move(onHotkey)) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(0x1A, 0x13, 0x21));  // shows at the preview's rounded corners
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"FrameForgeApp";
    RegisterClassExW(&wc);

    // 1600x820 page pixels, scaled for the screen's DPI.
    UINT dpi = GetDpiForSystem();
    RECT r{0, 0, MulDiv(1600, dpi, 96), MulDiv(820, dpi, 96)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    // WS_EX_APPWINDOW: keep the taskbar button even in game mode (a NOACTIVATE window loses it, so a
    // minimized FrameForge could not be brought back).
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_APPWINDOW, wc.lpszClassName, L"FrameForge", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, this);
    if (!hwnd_) throw std::runtime_error("CreateWindow failed");
    // Not quite opaque (254/255, invisible to the eye): browsers then don't count this window as covering them,
    // so the stream keeps drawing even when FrameForge sits on top of it. Measured: fully covered = 0 fps.
    SetLayeredWindowAttributes(hwnd_, 0, 254, LWA_ALPHA);

    // Dark title bar in the page's base colour (Windows 11).
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    COLORREF caption = RGB(0x1A, 0x13, 0x21);
    DwmSetWindowAttribute(hwnd_, 35 /*DWMWA_CAPTION_COLOR*/, &caption, sizeof(caption));

    // Composition tree: root -> [preview (game), web (page) on top].
    winrt::com_ptr<IDXGIDevice> dxgi;
    winrt::check_hresult(device->QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void()));
    winrt::check_hresult(DCompositionCreateDevice(dxgi.get(), __uuidof(IDCompositionDevice), dcomp_.put_void()));
    winrt::check_hresult(dcomp_->CreateTargetForHwnd(hwnd_, TRUE, target_.put()));
    winrt::check_hresult(dcomp_->CreateVisual(root_.put()));
    winrt::check_hresult(dcomp_->CreateVisual(preview_.put()));
    winrt::check_hresult(dcomp_->CreateVisual(web_.put()));
    winrt::check_hresult(dcomp_->CreateRectangleClip(clip_.put()));
    winrt::check_hresult(root_->AddVisual(preview_.get(), FALSE, nullptr));
    winrt::check_hresult(root_->AddVisual(web_.get(), TRUE, preview_.get()));
    winrt::check_hresult(target_->SetRoot(root_.get()));
    winrt::check_hresult(dcomp_->Commit());

    ShowWindow(hwnd_, SW_SHOW);

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, dataFolder.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) {
                    error_ = L"WebView2 couldn't start.";
                    return S_OK;
                }
                winrt::com_ptr<ICoreWebView2Environment3> env3;
                if (FAILED(env->QueryInterface(__uuidof(ICoreWebView2Environment3), env3.put_void()))) {
                    error_ = L"WebView2 is too old for this app.";
                    return S_OK;
                }
                env3->CreateCoreWebView2CompositionController(
                    hwnd_, Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                               [this](HRESULT r2, ICoreWebView2CompositionController* cc) -> HRESULT {
                                   if (FAILED(r2) || !cc) error_ = L"WebView2 couldn't create its view.";
                                   else OnController(cc);
                                   return S_OK;
                               })
                               .Get());
                return S_OK;
            })
            .Get());
    if (FAILED(hr)) error_ = L"WebView2 runtime not found.";
}

AppWindow::~AppWindow() {
    if (controller_) controller_->Close();
    if (IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

void AppWindow::OnController(ICoreWebView2CompositionController* cc) {
    comp_.copy_from(cc);
    controller_ = comp_.as<ICoreWebView2Controller>();
    comp_->put_RootVisualTarget(web_.get());
    if (auto c2 = controller_.try_as<ICoreWebView2Controller2>()) c2->put_DefaultBackgroundColor({0, 0, 0, 0});
    RECT rc;
    GetClientRect(hwnd_, &rc);
    controller_->put_Bounds(rc);
    controller_->get_CoreWebView2(webview_.put());

    winrt::com_ptr<ICoreWebView2Settings> settings;
    webview_->get_Settings(settings.put());
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_AreDevToolsEnabled(FALSE);

    if (auto w3 = webview_.try_as<ICoreWebView2_3>())
        w3->SetVirtualHostNameToFolderMapping(L"frameforge.ui", uiFolder_.c_str(),
                                              COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);

    EventRegistrationToken token;
    webview_->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR json = nullptr;
                if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json) {
                    std::wstring s = json;
                    CoTaskMemFree(json);
                    onMessage_(s);
                }
                return S_OK;
            })
            .Get(),
        &token);
    comp_->add_CursorChanged(Callback<ICoreWebView2CursorChangedEventHandler>(
                                 [this](ICoreWebView2CompositionController* sender, IUnknown*) -> HRESULT {
                                     sender->get_Cursor(&cursor_);
                                     SetCursor(cursor_);
                                     return S_OK;
                                 })
                                 .Get(),
                             &token);
    webview_->Navigate(L"https://frameforge.ui/index.html");
    dcomp_->Commit();
}

void AppWindow::Post(const std::wstring& json) {
    if (webview_) webview_->PostWebMessageAsJson(json.c_str());
}

void AppWindow::ShowPreview(IDXGISwapChain1* swapchain, RECT rect, float radius) {
    if (swapchain == shown_ && EqualRect(&rect, &shownRect_)) return;
    if (swapchain != shown_) preview_->SetContent(swapchain);
    preview_->SetOffsetX(float(rect.left));
    preview_->SetOffsetY(float(rect.top));
    clip_->SetLeft(0.0f);
    clip_->SetTop(0.0f);
    clip_->SetRight(float(rect.right - rect.left));
    clip_->SetBottom(float(rect.bottom - rect.top));
    clip_->SetTopLeftRadiusX(radius);
    clip_->SetTopLeftRadiusY(radius);
    clip_->SetTopRightRadiusX(radius);
    clip_->SetTopRightRadiusY(radius);
    clip_->SetBottomLeftRadiusX(radius);
    clip_->SetBottomLeftRadiusY(radius);
    clip_->SetBottomRightRadiusX(radius);
    clip_->SetBottomRightRadiusY(radius);
    preview_->SetClip(clip_.get());
    dcomp_->Commit();
    shown_ = swapchain;
    shownRect_ = rect;
}

void AppWindow::HidePreview() {
    if (!shown_) return;
    preview_->SetContent(nullptr);
    dcomp_->Commit();
    shown_ = nullptr;
    shownRect_ = {};
}

void AppWindow::SetGameMode(bool on) {
    if (on == gameMode_) return;
    gameMode_ = on;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, on ? (ex | WS_EX_NOACTIVATE) : (ex & ~LONG_PTR(WS_EX_NOACTIVATE)));
    SetWindowPos(hwnd_, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void AppWindow::ForwardMouse(UINT msg, WPARAM w, LPARAM l) {
    POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    UINT32 data = 0;
    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        ScreenToClient(hwnd_, &pt);  // wheel messages use screen coordinates
        data = UINT32(GET_WHEEL_DELTA_WPARAM(w));
    } else if (msg == WM_XBUTTONDOWN || msg == WM_XBUTTONUP || msg == WM_XBUTTONDBLCLK) {
        data = GET_XBUTTON_WPARAM(w);
    }
    if (msg == WM_MOUSELEAVE) {
        trackingMouse_ = false;
        pt = {};
    } else if (!trackingMouse_) {
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&t);
        trackingMouse_ = true;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) {
        SetCapture(hwnd_);
        if (!gameMode_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    } else if ((msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP) &&
               !(GET_KEYSTATE_WPARAM(w) & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) {
        ReleaseCapture();
    }
    // The WebView2 mouse event kinds are the window message numbers.
    comp_->SendMouseInput(COREWEBVIEW2_MOUSE_EVENT_KIND(msg),
                          COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS(msg == WM_MOUSELEAVE ? 0 : GET_KEYSTATE_WPARAM(w)), data,
                          pt);
}

LRESULT CALLBACK AppWindow::Proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<AppWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        self->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    return self ? self->Handle(msg, w, l) : DefWindowProcW(h, msg, w, l);
}

LRESULT AppWindow::Handle(UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_SIZE:
        if (controller_) {
            RECT rc;
            GetClientRect(hwnd_, &rc);
            controller_->put_Bounds(rc);
        }
        return 0;
    case WM_DPICHANGED: {
        auto* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && cursor_) {
            SetCursor(cursor_);
            return TRUE;
        }
        break;
    case WM_SETFOCUS:
        if (controller_ && !gameMode_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    case WM_MOUSEACTIVATE:
        if (gameMode_) return MA_NOACTIVATE;  // clicks work, focus stays with the game
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_MOUSELEAVE:
        if (comp_) {
            ForwardMouse(msg, w, l);
            return 0;
        }
        break;
    case WM_HOTKEY:
        if (onHotkey_) onHotkey_(int(w));
        return 0;
    case WM_ENDSESSION:  // Windows shutting down, or the installer/uninstaller asking FrameForge to close
        if (w) DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, w, l);
}
