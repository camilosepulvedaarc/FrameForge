#include "present/fsr1.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

// AMD's constant setup, compiled for the CPU (third_party/fsr1, MIT licence).
#pragma warning(push, 0)
#define A_CPU 1
#include "ffx_a.h"
#include "ffx_fsr1.h"
#pragma warning(pop)

// Loads `name`.cso (compiled at build time); if it's missing, compiles fsr1.hlsl now.
static winrt::com_ptr<ID3D11ComputeShader> CompileFsr(ID3D11Device* device, const std::wstring& dir, const wchar_t* name,
                                                      const char* entry, bool denoise = false) {
    winrt::com_ptr<ID3DBlob> code, errors;
    if (FAILED(D3DReadFileToBlob((dir + name + L".cso").c_str(), code.put()))) {
        code = nullptr;
        // FSR_RCAS_DENOISE: AMD's built-in option that sharpens grainy spots less (good for compressed streams).
        const D3D_SHADER_MACRO macros[] = {{"FSR_RCAS_DENOISE", "1"}, {nullptr, nullptr}};
        HRESULT hr = D3DCompileFromFile((dir + L"fsr1.hlsl").c_str(), denoise ? macros : nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                        entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
        if (FAILED(hr))
            throw std::runtime_error(errors ? (const char*)errors->GetBufferPointer() : "FSR 1 shaders not found next to the app");
    }
    winrt::com_ptr<ID3D11ComputeShader> cs;
    winrt::check_hresult(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, cs.put()));
    return cs;
}

Fsr1::Fsr1(ID3D11Device* device, const std::wstring& shaderDir) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());
    easu_ = CompileFsr(device, shaderDir, L"Easu", "Easu");
    rcas_ = CompileFsr(device, shaderDir, L"Rcas", "Rcas");
    rcasDenoise_ = CompileFsr(device, shaderDir, L"RcasDenoise", "Rcas", true);
    deband_ = CompileFsr(device, shaderDir, L"Deband", "Deband");

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 80;  // AMD's 4 x uint4 + one of ours (dither flag)
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    winrt::check_hresult(device_->CreateBuffer(&cb, nullptr, constants_.put()));

    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    winrt::check_hresult(device_->CreateSamplerState(&s, sampler_.put()));

    D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT};
    winrt::check_hresult(device_->CreateQuery(&q, disjoint_.put()));
    q.Query = D3D11_QUERY_TIMESTAMP;
    winrt::check_hresult(device_->CreateQuery(&q, begin_.put()));
    winrt::check_hresult(device_->CreateQuery(&q, end_.put()));
}

void Fsr1::Ensure(winrt::com_ptr<ID3D11Texture2D>& tex, winrt::com_ptr<ID3D11ShaderResourceView>& srv,
                  winrt::com_ptr<ID3D11UnorderedAccessView>& uav, SIZE& size, UINT w, UINT h, DXGI_FORMAT format) {
    if (tex && size.cx == LONG(w) && size.cy == LONG(h)) return;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    uav = nullptr;
    srv = nullptr;
    tex = nullptr;
    winrt::check_hresult(device_->CreateTexture2D(&d, nullptr, tex.put()));
    winrt::check_hresult(device_->CreateShaderResourceView(tex.get(), nullptr, srv.put()));
    winrt::check_hresult(device_->CreateUnorderedAccessView(tex.get(), nullptr, uav.put()));
    size = {LONG(w), LONG(h)};
}

void Fsr1::Dispatch(ID3D11ComputeShader* cs, ID3D11ShaderResourceView* in, ID3D11UnorderedAccessView* out,
                    const UINT (&con)[20], UINT w, UINT h, UINT tile) {
    D3D11_MAPPED_SUBRESOURCE m;
    winrt::check_hresult(context_->Map(constants_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
    memcpy(m.pData, con, sizeof(con));
    context_->Unmap(constants_.get(), 0);
    ID3D11Buffer* cbs[] = {constants_.get()};
    ID3D11SamplerState* samplers[] = {sampler_.get()};
    context_->CSSetShader(cs, nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, cbs);
    context_->CSSetSamplers(0, 1, samplers);
    context_->CSSetShaderResources(0, 1, &in);
    context_->CSSetUnorderedAccessViews(0, 1, &out, nullptr);
    context_->Dispatch((w + tile - 1) / tile, (h + tile - 1) / tile, 1);
    ID3D11ShaderResourceView* noSrv = nullptr;
    ID3D11UnorderedAccessView* noUav = nullptr;
    context_->CSSetShaderResources(0, 1, &noSrv);
    context_->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
}

ID3D11ShaderResourceView* Fsr1::Run(ID3D11ShaderResourceView* input, RECT region, SIZE inputSize, UINT outW, UINT outH,
                                    float amount, SIZE* outSize) {
    // Read last frame's timing if it's ready (no waiting).
    if (pending_) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 t0, t1;
        if (context_->GetData(disjoint_.get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            context_->GetData(begin_.get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            context_->GetData(end_.get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && !dj.Disjoint)
            gpuMs_ = double(t1 - t0) * 1000.0 / double(dj.Frequency);
        pending_ = false;
    }
    ++runs_;
    context_->Begin(disjoint_.get());
    context_->End(begin_.get());

    UINT rw = UINT(region.right - region.left), rh = UINT(region.bottom - region.top);
    const bool upscale = outW > rw || outH > rh;
    const bool sharpen = amount >= 0.01f;
    // Upscaling a part of the texture (a crop, or a window's client area) would read pixels just outside it at
    // the edges; in-between frames never write those, so the edge row would flicker. Cut it out first.
    const bool cutOut = upscale && (region.left != 0 || region.top != 0 || region.right != inputSize.cx ||
                                    region.bottom != inputSize.cy);
    if (deband_ && (debandOn_ || cutOut)) {
        // Deband first, at the stream's own size: sharpening and upscaling would only make the bands stronger.
        // 16-bit float, so the smoothed ramps keep their in-between values until the final (dithered) write.
        Ensure(dbTex_, dbSrv_, dbUav_, dbSize_, rw, rh, DXGI_FORMAT_R16G16B16A16_FLOAT);
        UINT c[20] = {UINT(region.left), UINT(region.top), rw, rh};
        const float thr = 3.0f / 255, radius = 12.0f;
        memcpy(&c[4], &thr, 4);
        memcpy(&c[5], &radius, 4);
        c[6] = debandOn_ ? 0u : 1u;  // 1 = copy only
        Dispatch(deband_.get(), input, dbUav_.get(), c, rw, rh, 8);
        input = dbSrv_.get();
        region = {0, 0, LONG(rw), LONG(rh)};
        inputSize = {LONG(rw), LONG(rh)};
    }
    if (!upscale && !sharpen) {  // nothing more to do: the caller draws the input (or the debanded copy)
        context_->End(end_.get());
        context_->End(disjoint_.get());
        pending_ = true;
        if (input == dbSrv_.get()) {
            if (outSize) *outSize = {LONG(rw), LONG(rh)};
            return input;
        }
        return nullptr;
    }
    // RCAS strength is 2^-stops x AMD's maximum, so stops = -log2(amount) makes the slider linear
    // (100% = max, 50% = half, 25% = quarter). Below 1% RCAS is skipped: 0% really means no sharpening.
    float stops = sharpen ? -std::log2(std::clamp(amount, 0.01f, 1.0f)) : 0.0f;
    ID3D11ShaderResourceView* sharpenInput = input;
    UINT w = rw, h = rh;
    UINT con[20] = {};
    UINT offX = UINT(region.left), offY = UINT(region.top);  // where RCAS reads from
    const UINT dither = debandOn_ ? 1u : 0u;  // after deband: dither the final 8-bit write
    if (upscale) {
        // Upscale only when the picture is shown bigger than the stream; EASU is built for upscaling.
        Ensure(upTex_, upSrv_, upUav_, upSize_, outW, outH);
        AU1* c = reinterpret_cast<AU1*>(con);
        FsrEasuConOffset(c, c + 4, c + 8, c + 12, AF1(rw), AF1(rh), AF1(inputSize.cx), AF1(inputSize.cy), AF1(outW),
                         AF1(outH), AF1(region.left), AF1(region.top));
        con[16] = sharpen ? 0u : dither;  // EASU's output is final only when there's no sharpening after it
        Dispatch(easu_.get(), input, upUav_.get(), con, outW, outH);
        sharpenInput = upSrv_.get();
        w = outW;
        h = outH;
        offX = offY = 0;
        if (!sharpen) {  // upscale only
            context_->End(end_.get());
            context_->End(disjoint_.get());
            pending_ = true;
            if (outSize) *outSize = {LONG(w), LONG(h)};
            return upSrv_.get();
        }
    }
    Ensure(outTex_, outSrv_, outUav_, outSize_, w, h);
    UINT rc[20] = {};
    rc[16] = dither;
    FsrRcasCon(reinterpret_cast<AU1*>(rc), AF1(stops));
    rc[4] = offX;
    rc[5] = offY;
    rc[6] = w | (h << 16);
    rc[7] = (maskGhosts_ && !upscale) ? 1u : 0u;  // EASU's output has no double-image mask
    Dispatch(denoise_ ? rcasDenoise_.get() : rcas_.get(), sharpenInput, outUav_.get(), rc, w, h);

    context_->End(end_.get());
    context_->End(disjoint_.get());
    pending_ = true;
    if (outSize) *outSize = {LONG(w), LONG(h)};
    return outSrv_.get();
}
