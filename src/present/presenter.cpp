#include "present/presenter.h"

#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <algorithm>
#include <cmath>

#include "present/fsr1.h"
#include <stdexcept>
#include <utility>
#include <vector>

static const char kShader[] = R"(
cbuffer Constants : register(b0) { float2 uvOffset; float2 uvScale; float alpha; float3 pad; };
Texture2D frameA : register(t0);
Texture2D frameB : register(t1);
SamplerState smp : register(s0);
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    VSOut o;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvOffset + uv * uvScale;
    return o;
}
float4 PS(VSOut i) : SV_Target {
    return float4(lerp(frameA.Sample(smp, i.uv).rgb, frameB.Sample(smp, i.uv).rgb, alpha), 1);
}
)";

static winrt::com_ptr<ID3DBlob> Compile(const char* entry, const char* target) {
    winrt::com_ptr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "presenter", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
    if (FAILED(hr)) throw std::runtime_error(errors ? (const char*)errors->GetBufferPointer() : "shader compile failed");
    return code;
}

// The monitor's exact refresh rate. Windows' display settings round it to whole Hz (59.94 -> 59, 143.98 -> 143),
// which would make the pacing beat drift; the display configuration has the exact fraction.
double MonitorRefresh(HMONITOR monitor, RECT* bounds) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(monitor, &mi);
    if (bounds) *bounds = mi.rcMonitor;
    UINT32 nPaths = 0, nModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(nPaths);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nModes);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data(), &nModes, modes.data(), nullptr) == ERROR_SUCCESS) {
            for (UINT32 i = 0; i < nPaths; ++i) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
                src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(src), paths[i].sourceInfo.adapterId,
                              paths[i].sourceInfo.id};
                if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, mi.szDevice) != 0)
                    continue;
                const DISPLAYCONFIG_RATIONAL& r = paths[i].targetInfo.refreshRate;
                if (r.Denominator && r.Numerator / double(r.Denominator) > 1) return r.Numerator / double(r.Denominator);
            }
        }
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        return dm.dmDisplayFrequency;
    return 60;
}

static int g_pendingHotkeys = 0;  // bit per hotkey id, read by Presenter::TakeHotkey

static LRESULT CALLBACK StandaloneProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_HOTKEY:  // global: work while the game has focus
        if (w == Presenter::kHotkeyStop) DestroyWindow(h);
        else g_pendingHotkeys |= 1 << int(w);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

Presenter::Presenter(ID3D11Device* device, HMONITOR monitor, bool windowed, bool standalone) : standalone_(standalone) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());

    WNDCLASSW wc{};
    wc.lpfnWndProc = standalone ? StandaloneProc : DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = standalone ? L"FrameForgeOutput" : L"FrameForgeOverlay";
    RegisterClassW(&wc);

    RECT m;
    refreshHz_ = MonitorRefresh(monitor, &m);
    DWORD style = WS_POPUP;
    RECT r = m;
    if (windowed) {
        style = WS_OVERLAPPEDWINDOW;
        int w = (m.right - m.left) / 2, h = w * 9 / 16;
        r = {m.left + w, m.top, m.left + 2 * w, m.top + h};  // client area on the right half
        AdjustWindowRect(&r, style, FALSE);
    }
    // Fullscreen = overlay: always on top, clicks pass through to the window below, never takes focus,
    // so the stream (and the controller) stay active underneath.
    DWORD exStyle = windowed ? 0
                             : WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    hwnd_ = CreateWindowExW(exStyle, wc.lpszClassName, L"FrameForge", style, r.left, r.top, r.right - r.left,
                            r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd_) throw std::runtime_error("CreateWindow failed");
    monitor_ = monitor;
    if (exStyle & WS_EX_LAYERED) SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    // If anything below fails, the window must not stay behind (a black, always-on-top, click-through window
    // over the screen): destroy it and pass the error on. It's only shown once everything is ready.
    try {
        SetupWindowSwapchain(windowed, standalone);
    } catch (...) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        throw;
    }
    if (windowed) {
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
    } else {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
}

void Presenter::SetupWindowSwapchain(bool windowed, bool standalone) {
    (void)windowed;
    if (standalone) {
        hotkeyOk_ = RegisterHotKey(hwnd_, kHotkeyStop, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F') != FALSE;
        RegisterHotKey(hwnd_, kHotkeyMode, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'M');
        RegisterHotKey(hwnd_, kHotkeySnapshot, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');
    }

    RECT client;
    GetClientRect(hwnd_, &client);
    width_ = client.right;
    height_ = client.bottom;

    // Swapchain: flip model, 2 buffers, at most 1 frame queued (keeps lag down).
    auto dxgiDevice = device_.as<IDXGIDevice1>();
    dxgiDevice->SetMaximumFrameLatency(1);
    winrt::com_ptr<IDXGIAdapter> adapter;
    winrt::check_hresult(dxgiDevice->GetAdapter(adapter.put()));
    winrt::com_ptr<IDXGIFactory2> factory;
    winrt::check_hresult(adapter->GetParent(__uuidof(IDXGIFactory2), factory.put_void()));

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width_;
    sd.Height = height_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    winrt::check_hresult(factory->CreateSwapChainForHwnd(device_.get(), hwnd_, &sd, nullptr, nullptr, swapchain_.put()));
    factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    CreateSwapchainCommon();
    CreateTargets();
    InitPipeline();
}

Presenter::Presenter(ID3D11Device* device, HMONITOR monitor, UINT width, UINT height) : standalone_(false) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());
    refreshHz_ = MonitorRefresh(monitor, nullptr);
    monitor_ = monitor;
    width_ = std::max(width, 16u);
    height_ = std::max(height, 16u);

    auto dxgiDevice = device_.as<IDXGIDevice1>();
    winrt::com_ptr<IDXGIAdapter> adapter;
    winrt::check_hresult(dxgiDevice->GetAdapter(adapter.put()));
    winrt::com_ptr<IDXGIFactory2> factory;
    winrt::check_hresult(adapter->GetParent(__uuidof(IDXGIFactory2), factory.put_void()));

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width_;
    sd.Height = height_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    winrt::check_hresult(factory->CreateSwapChainForComposition(device_.get(), &sd, nullptr, swapchain_.put()));

    CreateSwapchainCommon();
    CreateTargets();
    InitPipeline();
}

void Presenter::CreateSwapchainCommon() {
    // At most one frame waiting for the screen, signalled through a waitable object: the app waits on it before
    // drawing, so each frame is made from the newest capture just in time.
    auto sc2 = swapchain_.as<IDXGISwapChain2>();
    winrt::check_hresult(sc2->SetMaximumFrameLatency(1));
    waitable_.attach(sc2->GetFrameLatencyWaitableObject());
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    qpcFreq_ = f.QuadPart;
}

void Presenter::CreateTargets() {
    rtv_ = nullptr;
    d2dTarget_ = nullptr;
    winrt::com_ptr<ID3D11Texture2D> backbuffer;
    winrt::check_hresult(swapchain_->GetBuffer(0, __uuidof(ID3D11Texture2D), backbuffer.put_void()));
    winrt::check_hresult(device_->CreateRenderTargetView(backbuffer.get(), nullptr, rtv_.put()));
}

void Presenter::InitPipeline() {
    auto vsCode = Compile("VS", "vs_5_0");
    auto psCode = Compile("PS", "ps_5_0");
    winrt::check_hresult(device_->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, vs_.put()));
    winrt::check_hresult(device_->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, ps_.put()));

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    winrt::check_hresult(device_->CreateSamplerState(&samp, sampler_.put()));

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 32;
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    winrt::check_hresult(device_->CreateBuffer(&cb, nullptr, constants_.put()));

    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    rs.ScissorEnable = TRUE;
    winrt::check_hresult(device_->CreateRasterizerState(&rs, scissorState_.put()));
}

Presenter::~Presenter() {
    if (hwnd_ && IsWindow(hwnd_)) {
        if (standalone_)
            for (int id : {kHotkeyStop, kHotkeyMode, kHotkeySnapshot}) UnregisterHotKey(hwnd_, id);
        DestroyWindow(hwnd_);
    }
}

bool Presenter::TakeHotkey(int id) {
    bool hit = (g_pendingHotkeys & (1 << id)) != 0;
    g_pendingHotkeys &= ~(1 << id);
    return hit;
}

bool Presenter::PumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

void Presenter::Resize(UINT width, UINT height) {
    width = std::max(width, 16u);
    height = std::max(height, 16u);
    if (width == width_ && height == height_) return;
    width_ = width;
    height_ = height;
    rtv_ = nullptr;
    d2dTarget_ = nullptr;
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    if (d2d_) d2d_->SetTarget(nullptr);
    context_->Flush();
    winrt::check_hresult(swapchain_->ResizeBuffers(0, width_, height_, DXGI_FORMAT_UNKNOWN,
                                                   DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT));
    cachedKey_ = -1;
    CreateTargets();
}

void Presenter::DrawPart(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float alpha, RECT source,
                         SIZE texture, const D3D11_VIEWPORT& vp, LONG scissorLeft, LONG scissorRight) {
    LONG sw = source.right - source.left, sh = source.bottom - source.top;
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(context_->Map(constants_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        float* c = static_cast<float*>(mapped.pData);
        c[0] = float(source.left) / texture.cx;
        c[1] = float(source.top) / texture.cy;
        c[2] = float(sw) / texture.cx;
        c[3] = float(sh) / texture.cy;
        c[4] = alpha;
        c[5] = c[6] = c[7] = 0;
        context_->Unmap(constants_.get(), 0);
    }
    D3D11_RECT scissor{scissorLeft, 0, scissorRight, LONG(height_)};
    context_->RSSetViewports(1, &vp);
    context_->RSSetScissorRects(1, &scissor);
    ID3D11ShaderResourceView* views[] = {a, b};
    context_->PSSetShaderResources(0, 2, views);
    context_->Draw(3, 0);
}

void Presenter::Draw(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float alpha, RECT source, SIZE texture,
                     ID3D11ShaderResourceView* raw, float splitX) {
    const float black[4] = {0, 0, 0, 1};
    ID3D11RenderTargetView* rtv = rtv_.get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->ClearRenderTargetView(rtv, black);
    LONG sw = source.right - source.left, sh = source.bottom - source.top;
    if (!a || !b || sw <= 0 || sh <= 0) return;

    // Letterbox: keep the source aspect ratio. Whole pixels, so FSR's output lands 1:1 on screen pixels
    // (a fractional offset would resample it and blur the sharpening away).
    float srcAspect = float(sw) / sh, dstAspect = float(width_) / height_;
    float vw = float(width_), vh = float(height_);
    if (srcAspect > dstAspect) vh = vw / srcAspect; else vw = vh * srcAspect;
    const LONG iw = std::max(1L, std::lround(vw)), ih = std::max(1L, std::lround(vh));
    const LONG ix = (LONG(width_) - iw) / 2, iy = (LONG(height_) - ih) / 2;
    D3D11_VIEWPORT vp{float(ix), float(iy), float(iw), float(ih), 0, 1};

    ID3D11Buffer* cbs[] = {constants_.get()};
    ID3D11SamplerState* samplers[] = {sampler_.get()};
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vs_.get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, cbs);
    context_->PSSetShader(ps_.get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, cbs);
    context_->PSSetSamplers(0, 1, samplers);
    context_->RSSetState(scissorState_.get());

    LONG split = (raw && splitX > 0 && splitX < 1) ? LONG(splitX * width_) : 0;
    if (split > 0) DrawPart(raw, raw, 1.0f, source, texture, vp, 0, split);  // "before": the stream as it is
    ID3D11ShaderResourceView* up = nullptr;
    SIZE os{};
    if (fsr_ && a == b) {
        // FSR 1 makes a picture exactly the shown size, drawn 1:1 into the same viewport. It runs once per real
        // frame: while the same frame stays on screen (repeats, paced holds) the result is reused.
        // Valid only if FSR hasn't run since (its output texture is shared with in-between frames and the
        // other presenter, and may have been rewritten or recreated).
        if (frameKey_ >= 0 && frameKey_ == cachedKey_ && fsrAmount_ == cachedAmount_ && cachedOut_.cx == iw &&
            cachedOut_.cy == ih && fsr_->Runs() == cachedRuns_) {
            up = cachedUp_;
        } else {
            up = fsr_->Run(a, source, texture, UINT(iw), UINT(ih), fsrAmount_, &os);
            context_->OMSetRenderTargets(1, &rtv, nullptr);
            cachedRuns_ = fsr_->Runs();
            cachedKey_ = frameKey_;
            cachedAmount_ = fsrAmount_;
            cachedOut_ = {iw, ih};
            cachedUp_ = up;
        }
    }
    if (up) {
        DrawPart(up, up, 1.0f, RECT{0, 0, iw, ih}, SIZE{iw, ih}, vp, split, LONG(width_));
    } else {
        DrawPart(a, b, alpha, source, texture, vp, split, LONG(width_));
    }

    ID3D11ShaderResourceView* none[2] = {};
    context_->PSSetShaderResources(0, 2, none);
    context_->RSSetState(nullptr);
}

void Presenter::DrawText(const std::wstring& text) {
    if (text.empty()) return;
    if (!d2d_) {
        winrt::com_ptr<ID2D1Factory1> factory;
        winrt::check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                                               factory.put_void()));
        winrt::com_ptr<ID2D1Device> dev;
        winrt::check_hresult(factory->CreateDevice(device_.as<IDXGIDevice>().get(), dev.put()));
        winrt::check_hresult(dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2d_.put()));
        winrt::com_ptr<IDWriteFactory> dw;
        winrt::check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                 reinterpret_cast<IUnknown**>(dw.put())));
        winrt::check_hresult(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                                  DWRITE_FONT_STRETCH_NORMAL, 20.0f, L"en-us", textFormat_.put()));
        winrt::check_hresult(d2d_->CreateSolidColorBrush(D2D1::ColorF(0xF3EEF7), textBrush_.put()));
        winrt::check_hresult(d2d_->CreateSolidColorBrush(D2D1::ColorF(0x140F19, 0.72f), panelBrush_.put()));
    }
    if (!d2dTarget_) {
        winrt::com_ptr<IDXGISurface> surface;
        winrt::check_hresult(swapchain_->GetBuffer(0, __uuidof(IDXGISurface), surface.put_void()));
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        winrt::check_hresult(d2d_->CreateBitmapFromDxgiSurface(surface.get(), &props, d2dTarget_.put()));
    }
    d2d_->SetTarget(d2dTarget_.get());
    d2d_->BeginDraw();
    D2D1_RECT_F box = D2D1::RectF(32, 32, 32 + 500, 32 + 46);
    d2d_->FillRoundedRectangle(D2D1::RoundedRect(box, 12, 12), panelBrush_.get());
    D2D1_RECT_F textBox = D2D1::RectF(box.left + 18, box.top + 10, box.right - 12, box.bottom);
    d2d_->DrawText(text.c_str(), UINT32(text.size()), textFormat_.get(), textBox, textBrush_.get());
    d2d_->EndDraw();
    d2d_->SetTarget(nullptr);
}

HRESULT Presenter::Present(UINT syncInterval) {
    HRESULT hr = swapchain_->Present(syncInterval, 0);
    slotHeld_ = false;
    UINT id = 0;
    if (SUCCEEDED(hr) && (noteCapture_ > 0 || targetQpc_ > 0) && SUCCEEDED(swapchain_->GetLastPresentCount(&id))) {
        if (noteCapture_ > 0) {
            pendingShows_.push_back({id, noteCapture_, std::max(1u, syncInterval)});
            if (pendingShows_.size() > 64) pendingShows_.erase(pendingShows_.begin());
        }
        if (targetQpc_ > 0) {
            pendingTargets_.push_back({id, targetQpc_});
            if (pendingTargets_.size() > 64) pendingTargets_.erase(pendingTargets_.begin());
        }
    }
    noteCapture_ = 0;
    targetQpc_ = 0;
    if (SUCCEEDED(hr)) CollectLatency();
    return hr;
}

void Presenter::UpdateRefresh(HMONITOR monitor) {
    if (monitor) monitor_ = monitor;
    if (monitor_) refreshHz_ = MonitorRefresh(monitor_, nullptr);
}

// Windows reports which present was on screen at the latest refresh, and when (QPC). For each recorded
// present that has reached the screen: delay = that refresh's time - the capture time of the frame it showed.
// The reported present is also checked against the refresh it was drawn for (late latch misses).
void Presenter::CollectLatency() {
    if (pendingShows_.empty() && pendingTargets_.empty()) return;
    DXGI_FRAME_STATISTICS st{};
    if (FAILED(swapchain_->GetFrameStatistics(&st)) || st.SyncQPCTime.QuadPart == 0) return;
    const int64_t q = st.SyncQPCTime.QuadPart;
    const int64_t sync100ns = (q / qpcFreq_) * 10'000'000 + (q % qpcFreq_) * 10'000'000 / qpcFreq_;
    const double refreshMs = 1000.0 / std::max(1.0, refreshHz_);
    const int refreshesAgo = int(st.SyncRefreshCount - st.PresentRefreshCount);
    // SyncQPCTime is the latest refresh; the reported present first appeared (Sync - Present) refreshes earlier.
    const double reportedShownMs = sync100ns / 1e4 - double(refreshesAgo) * refreshMs;

    size_t passed = 0;
    for (auto& t : pendingTargets_) {
        if (int(st.PresentCount - t.presentId) < 0) break;
        if (t.presentId == st.PresentCount) {
            const double periodQpc = qpcFreq_ * refreshMs / 1000.0;
            const double shownQpc = double(q) - refreshesAgo * periodQpc;
            // Measured on Cam's PC (2026-11-27): a frame drawn before refresh N always shows at N+1 (overlay and
            // preview, click-through or not); that's the swapchain's queue, not a miss. A miss is a frame later
            // than that usual offset (learned as the smallest whole offset seen recently).
            const double offset = (shownQpc - double(t.qpc)) / periodQpc;
            const double whole = std::floor(offset + 0.5);
            usualOffset_ = misses_.checked == 0 ? whole : std::min(usualOffset_, whole);
            ++misses_.checked;
            misses_.offsetSum += offset;
            if (offset > usualOffset_ + 0.5) ++misses_.late;
        }
        ++passed;
    }
    pendingTargets_.erase(pendingTargets_.begin(), pendingTargets_.begin() + passed);
    if (pendingShows_.empty()) return;
    size_t done = 0;
    for (auto& p : pendingShows_) {
        if (int(st.PresentCount - p.presentId) < 0) break;  // not on screen yet
        // An older present than the reported one appeared about (difference x sync interval) refreshes earlier.
        double shownMs = reportedShownMs - double(st.PresentCount - p.presentId) * p.sync * refreshMs;
        double ms = shownMs - p.capture / 1e4;
        if (ms > 0 && ms < 500) latencySamples_.push_back(ms);
        ++done;
    }
    pendingShows_.erase(pendingShows_.begin(), pendingShows_.begin() + done);
}

int64_t Presenter::NextRefreshQpc() {
    DXGI_FRAME_STATISTICS st{};
    if (FAILED(swapchain_->GetFrameStatistics(&st)) || st.SyncQPCTime.QuadPart == 0) return 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double period = double(qpcFreq_) / std::max(1.0, refreshHz_);
    const double ahead = (now.QuadPart - st.SyncQPCTime.QuadPart) / period;
    if (ahead < 0 || ahead > 60) return 0;  // stale (nothing presented for a while): don't guess
    return st.SyncQPCTime.QuadPart + int64_t(std::ceil(ahead + 1e-3) * period);
}

Presenter::Latency Presenter::TakeLatency() {
    Latency l;
    if (latencySamples_.empty()) return l;
    std::vector<double> v = latencySamples_;
    latencySamples_.clear();
    double sum = 0;
    for (double x : v) sum += x;
    std::sort(v.begin(), v.end());
    l.avgMs = sum / v.size();
    l.p95Ms = v[std::min(v.size() - 1, size_t(v.size() * 0.95))];
    l.samples = int(v.size());
    return l;
}

void Presenter::SaveFrame(const std::wstring& bmpPath) {
    winrt::com_ptr<ID3D11Texture2D> backbuffer;
    winrt::check_hresult(swapchain_->GetBuffer(0, __uuidof(ID3D11Texture2D), backbuffer.put_void()));
    SaveTexture(backbuffer.get(), bmpPath);
}

void Presenter::SaveView(ID3D11ShaderResourceView* view, const std::wstring& bmpPath) {
    winrt::com_ptr<ID3D11Resource> res;
    view->GetResource(res.put());
    SaveTexture(res.as<ID3D11Texture2D>().get(), bmpPath);
}

void Presenter::SaveTexture(ID3D11Texture2D* source, const std::wstring& bmpPath) {
    winrt::com_ptr<ID3D11Texture2D> staging;
    D3D11_TEXTURE2D_DESC d;
    source->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    winrt::check_hresult(device_->CreateTexture2D(&d, nullptr, staging.put()));
    context_->CopyResource(staging.get(), source);
    D3D11_MAPPED_SUBRESOURCE m;
    winrt::check_hresult(context_->Map(staging.get(), 0, D3D11_MAP_READ, 0, &m));

    BITMAPINFOHEADER info{sizeof(info), LONG(d.Width), -LONG(d.Height), 1, 32, BI_RGB};
    BITMAPFILEHEADER file{0x4D42};
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + d.Width * d.Height * 4;
    FILE* f = nullptr;
    if (_wfopen_s(&f, bmpPath.c_str(), L"wb") == 0 && f) {
        fwrite(&file, sizeof(file), 1, f);
        fwrite(&info, sizeof(info), 1, f);
        // BMP stores blue-green-red; swap red and blue for RGBA textures.
        bool rgba = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
        std::vector<BYTE> row(d.Width * 4);
        for (UINT y = 0; y < d.Height; ++y) {
            memcpy(row.data(), static_cast<BYTE*>(m.pData) + y * m.RowPitch, row.size());
            if (rgba)
                for (UINT x = 0; x < d.Width; ++x) std::swap(row[x * 4], row[x * 4 + 2]);
            fwrite(row.data(), 1, row.size(), f);
        }
        fclose(f);
    }
    context_->Unmap(staging.get(), 0);
}

void Presenter::SetTitle(const std::wstring& title) {
    if (hwnd_) SetWindowTextW(hwnd_, title.c_str());
}
