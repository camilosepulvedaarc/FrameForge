#pragma once
// Mouse handling while fullscreen. A nearly invisible layer over the picture catches the mouse without ever taking
// focus: it hides the cursor after 2 s without moving, and hands every click and scroll to the frame loop, which
// passes it to the stream at the matching spot (so a click never lands on whatever window happens to be under the
// picture, which would take focus from the stream). A round X in the top-right corner, shown with the cursor,
// leaves fullscreen.
#include <windows.h>
#include <vector>

class FullscreenControls {
public:
    explicit FullscreenControls(HMONITOR monitor);
    ~FullscreenControls();
    FullscreenControls(const FullscreenControls&) = delete;
    FullscreenControls& operator=(const FullscreenControls&) = delete;

    void Update();  // once per frame loop: follows the mouse, shows or hides the cursor and the X
    bool CloseRequested() const { return closeRequested_; }  // the X was clicked

    // A mouse action on the picture, for the stream. msg: WM_LBUTTONDOWN/UP, WM_RBUTTONDOWN/UP or WM_MOUSEWHEEL.
    struct Input { UINT msg; POINT screen; short wheel; };
    std::vector<Input> TakeInput();
    RECT Monitor() const { return monitor_; }

private:
    static LRESULT CALLBACK CatcherProc(HWND h, UINT msg, WPARAM w, LPARAM l);
    static LRESULT CALLBACK ButtonProc(HWND h, UINT msg, WPARAM w, LPARAM l);
    void Paint();

    RECT monitor_{};
    HWND catcher_ = nullptr;  // the invisible layer over the picture
    HWND button_ = nullptr;   // the X
    int size_ = 48;
    bool hidden_ = false, hover_ = false, buttonShown_ = false, closeRequested_ = false;
    POINT last_{};
    ULONGLONG lastMove_ = 0;
    ULONG_PTR gdiplus_ = 0;
    std::vector<Input> input_;
};
