#pragma once
// Mouse handling while fullscreen: the cursor hides after 2 s without moving, and a round X in the top-right corner
// (shown with the cursor) leaves fullscreen. The picture itself stays click-through, so clicks still reach the
// stream; nothing here ever takes focus from it.
#include <windows.h>

class FullscreenControls {
public:
    explicit FullscreenControls(HMONITOR monitor);
    ~FullscreenControls();
    FullscreenControls(const FullscreenControls&) = delete;
    FullscreenControls& operator=(const FullscreenControls&) = delete;

    void Update();  // once per frame loop: follows the mouse, shows or hides the cursor and the X
    bool CloseRequested() const { return closeRequested_; }  // the X was clicked

private:
    static LRESULT CALLBACK HiderProc(HWND h, UINT msg, WPARAM w, LPARAM l);
    static LRESULT CALLBACK ButtonProc(HWND h, UINT msg, WPARAM w, LPARAM l);
    void ShowCursorAgain();
    void Paint();

    RECT monitor_{};
    HWND hider_ = nullptr;   // invisible full-screen layer that only exists to hide the cursor while idle
    HWND button_ = nullptr;  // the X
    int size_ = 48;
    bool hidden_ = false, hover_ = false, buttonShown_ = false, closeRequested_ = false;
    POINT last_{};
    ULONGLONG lastMove_ = 0;
    ULONG_PTR gdiplus_ = 0;
};
