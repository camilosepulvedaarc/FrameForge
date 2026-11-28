#include "ui/fullscreen_controls.h"

#include <windowsx.h>

#include <algorithm>
#include <objidl.h>
namespace Gdiplus {  // GDI+ headers expect min/max, which NOMINMAX turns off
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

static constexpr ULONGLONG kIdleMs = 2000;  // cursor and X hide after this long without the mouse moving

static FullscreenControls* Self(HWND h) { return reinterpret_cast<FullscreenControls*>(GetWindowLongPtrW(h, GWLP_USERDATA)); }

static HWND MakeWindow(const wchar_t* cls, WNDPROC proc, HCURSOR cursor, void* self) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = cursor;
    wc.lpszClassName = cls;
    RegisterClassW(&wc);  // fails harmlessly if already registered
    // Always on top, never activated (the stream keeps focus), no taskbar button.
    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls, L"", WS_POPUP, 0, 0, 1,
                             1, nullptr, nullptr, wc.hInstance, nullptr);
    if (h) SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return h;
}

FullscreenControls::FullscreenControls(HMONITOR monitor) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(monitor, &mi);
    monitor_ = mi.rcMonitor;
    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&gdiplus_, &in, nullptr);

    // Nearly invisible (alpha 1 of 255, so it still catches the mouse), always over the picture, never activated.
    catcher_ = MakeWindow(L"FrameForgeMouseCatcher", CatcherProc, nullptr, this);
    if (catcher_) {
        SetLayeredWindowAttributes(catcher_, 0, 1, LWA_ALPHA);
        SetWindowPos(catcher_, HWND_TOPMOST, monitor_.left, monitor_.top, monitor_.right - monitor_.left,
                     monitor_.bottom - monitor_.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    button_ = MakeWindow(L"FrameForgeCloseButton", ButtonProc, LoadCursorW(nullptr, IDC_HAND), this);
    if (button_) {
        size_ = MulDiv(48, GetDpiForWindow(button_), 96);
        const int margin = MulDiv(24, GetDpiForWindow(button_), 96);
        SetWindowPos(button_, HWND_TOPMOST, monitor_.right - margin - size_, monitor_.top + margin, size_, size_, SWP_NOACTIVATE);
        Paint();
    }
    GetCursorPos(&last_);
    lastMove_ = GetTickCount64();  // show the X for the first 2 s, so it's discoverable
}

FullscreenControls::~FullscreenControls() {
    if (catcher_) DestroyWindow(catcher_);
    if (button_) DestroyWindow(button_);
    if (gdiplus_) Gdiplus::GdiplusShutdown(gdiplus_);
}

std::vector<FullscreenControls::Input> FullscreenControls::TakeInput() {
    std::vector<Input> out;
    out.swap(input_);
    return out;
}

void FullscreenControls::Update() {
    POINT p;
    if (!GetCursorPos(&p)) return;
    const ULONGLONG now = GetTickCount64();
    if (p.x != last_.x || p.y != last_.y) {
        last_ = p;
        lastMove_ = now;
        hidden_ = false;  // the catcher shows the arrow again (WM_SETCURSOR on the move)
    }
    const bool onScreen = PtInRect(&monitor_, p) != FALSE;
    const bool idle = now - lastMove_ > kIdleMs;
    const bool wantButton = onScreen && (!idle || hover_);
    if (button_ && wantButton != buttonShown_) {
        if (wantButton) SetWindowPos(button_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else ShowWindow(button_, SW_HIDE);
        buttonShown_ = wantButton;
    }
    if (idle && !hover_ && !hidden_) {
        hidden_ = true;
        if (catcher_ && WindowFromPoint(p) == catcher_) SetCursor(nullptr);  // hide it now, not on the next move
    }
}

// The X: a dark round button in FrameForge's colours, drawn smooth (per-pixel alpha).
void FullscreenControls::Paint() {
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size_, -size_, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) {
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return;
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    {
        Gdiplus::Bitmap canvas(size_, size_, size_ * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        Gdiplus::Graphics g(&canvas);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        const float s = float(size_), line = s / 24.0f;
        Gdiplus::SolidBrush fill(hover_ ? Gdiplus::Color(240, 0x4B, 0x2C, 0x66) : Gdiplus::Color(215, 0x1A, 0x13, 0x21));
        g.FillEllipse(&fill, line, line, s - 2 * line, s - 2 * line);
        Gdiplus::Pen ring(hover_ ? Gdiplus::Color(255, 0x4E, 0xE0, 0xA0) : Gdiplus::Color(255, 0x6A, 0x3F, 0x8C), line);
        g.DrawEllipse(&ring, line, line, s - 2 * line, s - 2 * line);
        Gdiplus::Pen cross(Gdiplus::Color(255, 0xF3, 0xEE, 0xF7), 2.2f * line);
        cross.SetStartCap(Gdiplus::LineCapRound);
        cross.SetEndCap(Gdiplus::LineCapRound);
        const float a = s * 0.36f, b = s * 0.64f;
        g.DrawLine(&cross, a, a, b, b);
        g.DrawLine(&cross, b, a, a, b);
    }
    POINT src{0, 0};
    SIZE sz{size_, size_};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(button_, screen, nullptr, &sz, dc, &src, 0, &blend, ULW_ALPHA);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

LRESULT CALLBACK FullscreenControls::CatcherProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    FullscreenControls* self = Self(h);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // clicking it never takes focus
    case WM_SETCURSOR:
        SetCursor(self && self->hidden_ ? nullptr : LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MOUSEWHEEL:
        if (self) {
            // Client coordinates (screen coordinates for the wheel) -> screen.
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            if (msg != WM_MOUSEWHEEL) ClientToScreen(h, &pt);
            self->input_.push_back({msg, pt, msg == WM_MOUSEWHEEL ? short(GET_WHEEL_DELTA_WPARAM(w)) : short(0)});
            self->lastMove_ = GetTickCount64();
            self->hidden_ = false;
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

LRESULT CALLBACK FullscreenControls::ButtonProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    FullscreenControls* self = Self(h);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
        if (self && !self->hover_) {
            self->hover_ = true;
            self->Paint();
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
        }
        return 0;
    case WM_MOUSELEAVE:
        if (self) {
            self->hover_ = false;
            self->Paint();
        }
        return 0;
    case WM_LBUTTONUP:
        if (self) self->closeRequested_ = true;  // the frame loop leaves fullscreen (not from inside this window)
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}
