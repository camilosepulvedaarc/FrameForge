#pragma once
// The FrameForge app window: the HTML interface (WebView2) on top, the live game picture underneath.
// Both are DirectComposition visuals, so the page can draw chips and the split handle over the picture
// wherever the page is transparent.
#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <functional>
#include <string>
#include <winrt/base.h>

#include "WebView2.h"

class AppWindow {
public:
    using MessageHandler = std::function<void(const std::wstring& json)>;
    using HotkeyHandler = std::function<void(int id)>;

    AppWindow(ID3D11Device* device, const std::wstring& uiFolder, const std::wstring& dataFolder,
              MessageHandler onMessage, HotkeyHandler onHotkey);
    ~AppWindow();

    HWND Hwnd() const { return hwnd_; }
    const std::wstring& Error() const { return error_; }  // set if WebView2 couldn't start
    void Post(const std::wstring& json);                   // message to the page

    // Shows `swapchain` at `rect` (client pixels) with rounded corners, under the page. Cheap to call every frame.
    void ShowPreview(IDXGISwapChain1* swapchain, RECT rect, float radius);
    void HidePreview();

    // Game mode: the window stays on top but clicking it never takes focus, so the stream window keeps the
    // keyboard and controller. Off while the user needs to type (Settings page).
    void SetGameMode(bool on);
    bool GameMode() const { return gameMode_; }

private:
    static LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM w, LPARAM l);
    LRESULT Handle(UINT msg, WPARAM w, LPARAM l);
    void OnController(ICoreWebView2CompositionController* cc);
    void ForwardMouse(UINT msg, WPARAM w, LPARAM l);

    HWND hwnd_ = nullptr;
    std::wstring uiFolder_, error_;
    MessageHandler onMessage_;
    HotkeyHandler onHotkey_;

    winrt::com_ptr<IDCompositionDevice> dcomp_;
    winrt::com_ptr<IDCompositionTarget> target_;
    winrt::com_ptr<IDCompositionVisual> root_, preview_, web_;
    winrt::com_ptr<IDCompositionRectangleClip> clip_;
    IDXGISwapChain1* shown_ = nullptr;
    RECT shownRect_{};

    winrt::com_ptr<ICoreWebView2CompositionController> comp_;
    winrt::com_ptr<ICoreWebView2Controller> controller_;
    winrt::com_ptr<ICoreWebView2> webview_;
    HCURSOR cursor_ = nullptr;
    bool trackingMouse_ = false;
    bool gameMode_ = false;
};
