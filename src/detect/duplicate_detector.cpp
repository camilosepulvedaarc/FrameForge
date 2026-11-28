#include "detect/duplicate_detector.h"

#include <d3dcompiler.h>
#include <stdexcept>

static const char kShader[] = R"(
cbuffer Constants : register(b0) { int2 origin; int2 size; int step; float delta; int2 pad; };
Texture2D<float4> A : register(t0);
Texture2D<float4> B : register(t1);
RWByteAddressBuffer changed : register(u0);
[numthreads(16, 16, 1)]
void CS(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy) * step;
    if (p.x >= size.x || p.y >= size.y) return;
    p += origin;
    float3 d = abs(A.Load(int3(p, 0)).rgb - B.Load(int3(p, 0)).rgb);
    float m = max(d.r, max(d.g, d.b));
    if (m > delta) changed.InterlockedAdd(0, 1);
    changed.InterlockedAdd(4, uint(m * 255 + 0.5));  // total difference, for the average error
}
)";

DuplicateDetector::DuplicateDetector(ID3D11Device* device) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());

    winrt::com_ptr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "detector", nullptr, nullptr, "CS", "cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put())))
        throw std::runtime_error(errors ? (const char*)errors->GetBufferPointer() : "detector compile failed");
    winrt::check_hresult(device_->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader_.put()));

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 32;
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    winrt::check_hresult(device_->CreateBuffer(&cb, nullptr, constants_.put()));

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 16;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    winrt::check_hresult(device_->CreateBuffer(&bd, nullptr, counter_.put()));
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    ud.Buffer.NumElements = 4;
    ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    winrt::check_hresult(device_->CreateUnorderedAccessView(counter_.get(), &ud, counterView_.put()));

    D3D11_BUFFER_DESC rb{};
    rb.ByteWidth = 16;
    rb.Usage = D3D11_USAGE_STAGING;
    rb.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    winrt::check_hresult(device_->CreateBuffer(&rb, nullptr, readback_.put()));
}

float DuplicateDetector::ChangedFraction(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, const RECT& region) {
    return Compare(a, b, region).changed;
}

DuplicateDetector::Result DuplicateDetector::Compare(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b,
                                                     const RECT& region) {
    int w = region.right - region.left, h = region.bottom - region.top;
    if (w <= 0 || h <= 0) return {1.0f, 1.0f};

    D3D11_MAPPED_SUBRESOURCE mapped;
    winrt::check_hresult(context_->Map(constants_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
    int* c = static_cast<int*>(mapped.pData);
    c[0] = region.left;
    c[1] = region.top;
    c[2] = w;
    c[3] = h;
    c[4] = kStep;
    reinterpret_cast<float*>(c)[5] = 8.0f / 255.0f;  // ignore changes smaller than this (compression noise)
    context_->Unmap(constants_.get(), 0);

    const UINT zero[4] = {};
    context_->ClearUnorderedAccessViewUint(counterView_.get(), zero);
    ID3D11ShaderResourceView* views[] = {a, b};
    ID3D11Buffer* cbs[] = {constants_.get()};
    ID3D11UnorderedAccessView* uav = counterView_.get();
    context_->CSSetShader(shader_.get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, cbs);
    context_->CSSetShaderResources(0, 2, views);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    int sx = (w + kStep - 1) / kStep, sy = (h + kStep - 1) / kStep;
    context_->Dispatch((sx + 15) / 16, (sy + 15) / 16, 1);

    ID3D11ShaderResourceView* noViews[2] = {};
    ID3D11UnorderedAccessView* noUav = nullptr;
    context_->CSSetShaderResources(0, 2, noViews);
    context_->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);

    // Read the count back right away. It's a 4-byte read after a tiny dispatch, so the wait is short.
    context_->CopyResource(readback_.get(), counter_.get());
    winrt::check_hresult(context_->Map(readback_.get(), 0, D3D11_MAP_READ, 0, &mapped));
    const UINT* r = static_cast<const UINT*>(mapped.pData);
    UINT count = r[0], total = r[1];
    context_->Unmap(readback_.get(), 0);
    float samples = float(sx * sy);
    return {count / samples, total / samples / 255.0f};
}
