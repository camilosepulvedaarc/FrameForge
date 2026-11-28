#include "interp/fast/fast_interp.h"

#include <DirectXPackedVector.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <vector>

static const char kShaders[] = R"(
cbuffer Constants : register(b0) {
    int2 origin; int2 size;      // source rectangle in full-size texels
    int2 qsize; int2 blocks;     // quarter-size image and block grid
    int range; float t; int useFlow; float lambda;  // range: coarse search in 1/16-size pixels
    float2 texSize; int2 s16;                       // s16: 1/16-size image
    float ghost; float3 pad;                        // Smart Blend strength, 0..1
};
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

// ---- 1. Quarter-size brightness image ----
Texture2D<float4> downSrc : register(t0);
RWTexture2D<float> lumOut : register(u0);
[numthreads(8, 8, 1)]
void Down(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= qsize)) return;
    int2 base = origin + int2(id.xy) * 4;
    float s = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x) s += Luma(downSrc.Load(int3(base + int2(x, y), 0)).rgb);
    lumOut[id.xy] = s / 16;
}

// ---- 1b. 1/16-size brightness image, from the quarter-size one ----
Texture2D<float> down16Src : register(t0);
[numthreads(8, 8, 1)]
void Down16(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= s16)) return;
    float s = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x) s += down16Src.Load(int3(int2(id.xy) * 4 + int2(x, y), 0));
    lumOut[id.xy] = s / 16;
}

// ---- 2. Block matching, coarse to fine: 1/16 size, then quarter size, then full size ----
Texture2D<float> qa : register(t0);
Texture2D<float> qb : register(t1);
Texture2D<float4> fa : register(t2);
Texture2D<float4> fb : register(t3);
Texture2D<float> sa : register(t4);
Texture2D<float> sb : register(t5);
RWTexture2D<float4> flowOut : register(u0);
float SA(int2 p) { return sa.Load(int3(clamp(p, int2(0, 0), s16 - 1), 0)); }
float SB(int2 p) { return sb.Load(int3(clamp(p, int2(0, 0), s16 - 1), 0)); }
float QA(int2 p) { return qa.Load(int3(clamp(p, int2(0, 0), qsize - 1), 0)); }
float QB(int2 p) { return qb.Load(int3(clamp(p, int2(0, 0), qsize - 1), 0)); }
float FA(int2 p) { return Luma(fa.Load(int3(clamp(p, origin, origin + size - 1), 0)).rgb); }
float FB(int2 p) { return Luma(fb.Load(int3(clamp(p, origin, origin + size - 1), 0)).rgb); }
// Mean brightness difference over a 32x32 block (every 2nd pixel), comparing B at p with A at p + off.
float FullSAD(int2 bo, int2 off) {
    float s = 0;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            int2 p = bo + int2(x, y) * 2;
            s += abs(FB(p) - FA(p + off));
        }
    return s / 256;
}
[numthreads(8, 8, 1)]
void Match(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= blocks)) return;
    // Level 1 (1/16 size): every offset within +-range, using a 4x4 window around the block
    // (the block itself is 2x2 pixels at this size). Small bias toward no motion.
    int2 b16 = int2(id.xy) * 2 - 1;
    float w16[16];
    for (int k = 0; k < 16; ++k) w16[k] = SB(b16 + int2(k % 4, k / 4));
    float best16 = 1e9;
    int2 d16 = int2(0, 0);
    for (int sy = -range; sy <= range; ++sy)
        for (int sx = -range; sx <= range; ++sx) {
            float s = 0;
            for (int j = 0; j < 16; ++j) s += abs(w16[j] - SA(b16 + int2(j % 4, j / 4) + int2(sx, sy)));
            s = s / 16 + lambda * 4 * length(float2(sx, sy));
            if (s < best16) { best16 = s; d16 = int2(sx, sy); }
        }

    // Level 2 (quarter size): +-2 around the coarse answer, and +-2 around zero (for static things like a HUD).
    int2 bq = int2(id.xy) * 8;
    float bv[64];
    for (int i = 0; i < 64; ++i) bv[i] = QB(bq + int2(i % 8, i / 8));
    float best = 1e9;
    int2 bd = int2(0, 0);
    for (int which = 0; which < 2; ++which) {
        int2 around = which == 0 ? d16 * 4 : int2(0, 0);
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                int2 d = around + int2(dx, dy);
                float s = 0;
                for (int j = 0; j < 64; ++j) s += abs(bv[j] - QA(bq + int2(j % 8, j / 8) + d));
                s = s / 64 + lambda * length(float2(d));
                if (s < best) { best = s; bd = d; }
            }
    }

    // Level 3 (full size): +-3 around the quarter-size answer, then a parabola fit for sub-pixel.
    int2 bo = origin + int2(id.xy) * 32;
    int2 c = bd * 4;
    // On flat areas many offsets match equally well; a tiny bias toward no motion breaks the tie
    // (without it the first offset tried, (-3,-3), won and shifted edges of flat areas).
    float sads[49];
    float bestFull = 1e9, bestScore = 1e9;
    int2 bi = int2(3, 3);
    for (int ry = 0; ry < 7; ++ry)
        for (int rx = 0; rx < 7; ++rx) {
            int2 off = c + int2(rx - 3, ry - 3);
            float s = FullSAD(bo, off);
            sads[ry * 7 + rx] = s;
            float score = s + lambda * 0.25 * length(float2(off));
            if (score < bestScore) { bestScore = score; bestFull = s; bi = int2(rx, ry); }
        }
    float2 frac = float2(0, 0);
    if (bi.x > 0 && bi.x < 6) {
        float l = sads[bi.y * 7 + bi.x - 1], r = sads[bi.y * 7 + bi.x + 1], d = l - 2 * bestFull + r;
        if (d > 1e-6) frac.x = clamp(0.5 * (l - r) / d, -0.5, 0.5);
    }
    if (bi.y > 0 && bi.y < 6) {
        float u = sads[(bi.y - 1) * 7 + bi.x], w = sads[(bi.y + 1) * 7 + bi.x], d = u - 2 * bestFull + w;
        if (d > 1e-6) frac.y = clamp(0.5 * (u - w) / d, -0.5, 0.5);
    }
    float2 F = float2(c + bi - 3) + frac;
    flowOut[id.xy] = float4(F, bestFull, FullSAD(bo, int2(0, 0)));
}

// ---- 3. In-between frame at time t ----
Texture2D<float4> ia : register(t0);
Texture2D<float4> ib : register(t1);
Texture2D<float4> flowIn : register(t2);
SamplerState lin : register(s0);
RWTexture2D<unorm float4> frameOut : register(u0);
[numthreads(8, 8, 1)]
void Interp(uint3 id : SV_DispatchThreadID) {
    if (any(int2(id.xy) >= size)) return;
    int2 p = origin + int2(id.xy);
    float2 m = float2(p) + 0.5;
    float4 plain = lerp(ia.SampleLevel(lin, m / texSize, 0), ib.SampleLevel(lin, m / texSize, 0), t);
    float4 result = plain;
    if (useFlow) {
        float4 f = flowIn.SampleLevel(lin, (float2(id.xy) + 0.5) / 32.0 / float2(blocks), 0);
        float4 wa = ia.SampleLevel(lin, (m + t * f.xy) / texSize, 0);
        float4 wb = ib.SampleLevel(lin, (m - (1 - t) * f.xy) / texSize, 0);
        // Where no good match was found (things appearing or disappearing), fall back to the plain blend.
        float bad = saturate((f.z - 0.03) / 0.05);
        result = lerp(lerp(wa, wb, t), plain, bad);
        // Where it fell back to the plain blend, the pixel is a double image: mark it (alpha) so the sharpener
        // leaves it alone, as in Blend.
        frameOut[p] = float4(result.rgb, 1 - bad * (1 - abs(2 * t - 1)));
        return;
    }
    // Smart Blend: how different the frames are around this pixel, over a 7x7 px area. Each of the 9 taps
    // sits between 4 pixels, so the linear sampler averages them (36 px for the cost of 9): grain and
    // compression blocks don't flip the mask, and the switch is soft (no hard edges).
    float d = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 uv = (m + float2(x, y) * 3 + 0.5) / texSize;
            d += abs(Luma(ia.SampleLevel(lin, uv, 0).rgb) - Luma(ib.SampleLevel(lin, uv, 0).rgb));
        }
    d /= 9;
    float moving = saturate((d - 0.03) / 0.08);
    // Where things move a lot, show the newer real frame right away (motion appears without waiting for
    // the fade); calm areas keep the smooth fade.
    float w = lerp(t, 1.0, ghost * moving);
    result = lerp(ia.SampleLevel(lin, m / texSize, 0), ib.SampleLevel(lin, m / texSize, 0), w);
    // Alpha marks how much this pixel is a double image (two different pictures mixed), so the sharpener
    // can leave it alone instead of sharpening both edges. 1 = a clean picture.
    float differ = saturate((d - 0.01) / 0.03);
    frameOut[p] = float4(result.rgb, 1 - differ * (1 - abs(2 * w - 1)));
}
)";

static winrt::com_ptr<ID3D11ComputeShader> CompileCS(ID3D11Device* device, const char* entry) {
    winrt::com_ptr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "fast_interp", nullptr, nullptr, entry, "cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put())))
        throw std::runtime_error(errors ? (const char*)errors->GetBufferPointer() : "fast_interp compile failed");
    winrt::com_ptr<ID3D11ComputeShader> cs;
    winrt::check_hresult(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, cs.put()));
    return cs;
}

static void MakeTexture(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT format, winrt::com_ptr<ID3D11Texture2D>& tex,
                        winrt::com_ptr<ID3D11ShaderResourceView>& view, winrt::com_ptr<ID3D11UnorderedAccessView>& uav) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    uav = nullptr;
    view = nullptr;
    tex = nullptr;
    winrt::check_hresult(device->CreateTexture2D(&d, nullptr, tex.put()));
    winrt::check_hresult(device->CreateShaderResourceView(tex.get(), nullptr, view.put()));
    winrt::check_hresult(device->CreateUnorderedAccessView(tex.get(), nullptr, uav.put()));
}

void FastInterpolator::GpuTimer::Init(ID3D11Device* device) {
    D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT};
    winrt::check_hresult(device->CreateQuery(&q, disjoint.put()));
    q.Query = D3D11_QUERY_TIMESTAMP;
    winrt::check_hresult(device->CreateQuery(&q, begin.put()));
    winrt::check_hresult(device->CreateQuery(&q, end.put()));
}

void FastInterpolator::GpuTimer::Begin(ID3D11DeviceContext* ctx) {
    if (pending) {  // read the previous measurement if the GPU has finished it
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 t0, t1;
        if (ctx->GetData(disjoint.get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            ctx->GetData(begin.get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            ctx->GetData(end.get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && !dj.Disjoint)
            ms = double(t1 - t0) * 1000.0 / double(dj.Frequency);
        pending = false;
    }
    ctx->Begin(disjoint.get());
    ctx->End(begin.get());
}

void FastInterpolator::GpuTimer::End(ID3D11DeviceContext* ctx) {
    ctx->End(end.get());
    ctx->End(disjoint.get());
    pending = true;
}

FastInterpolator::FastInterpolator(ID3D11Device* device, int searchPixels)
    : range_(std::max(1, (searchPixels + 15) / 16)) {
    device_.copy_from(device);
    device_->GetImmediateContext(context_.put());
    flowTimer_.Init(device);
    interpTimer_.Init(device);
    down_ = CompileCS(device, "Down");
    down16_ = CompileCS(device, "Down16");
    match_ = CompileCS(device, "Match");
    interp_ = CompileCS(device, "Interp");

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    winrt::check_hresult(device_->CreateBuffer(&cb, nullptr, constants_.put()));

    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    winrt::check_hresult(device_->CreateSamplerState(&s, linear_.put()));
}

void FastInterpolator::Prepare(const RECT& region, SIZE texSize, float t, bool useFlow) {
    SIZE rs{region.right - region.left, region.bottom - region.top};
    if (rs.cx != regionSize_.cx || rs.cy != regionSize_.cy) {
        regionSize_ = rs;
        LONG qw = std::max<LONG>(rs.cx / 4, 1), qh = std::max<LONG>(rs.cy / 4, 1);
        blocks_ = {std::max<LONG>(qw / 8, 1), std::max<LONG>(qh / 8, 1)};
        MakeTexture(device_.get(), qw, qh, DXGI_FORMAT_R32_FLOAT, lumA_, lumAView_, lumAUav_);
        MakeTexture(device_.get(), qw, qh, DXGI_FORMAT_R32_FLOAT, lumB_, lumBView_, lumBUav_);
        s16_ = {std::max<LONG>(qw / 4, 1), std::max<LONG>(qh / 4, 1)};
        MakeTexture(device_.get(), s16_.cx, s16_.cy, DXGI_FORMAT_R32_FLOAT, lum16A_, lum16AView_, lum16AUav_);
        MakeTexture(device_.get(), s16_.cx, s16_.cy, DXGI_FORMAT_R32_FLOAT, lum16B_, lum16BView_, lum16BUav_);
        MakeTexture(device_.get(), blocks_.cx, blocks_.cy, DXGI_FORMAT_R16G16B16A16_FLOAT, flow_, flowView_, flowUav_);
        D3D11_TEXTURE2D_DESC d;
        flow_->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        flowReadback_ = nullptr;
        winrt::check_hresult(device_->CreateTexture2D(&d, nullptr, flowReadback_.put()));
        // No motion until the first estimate.
        const float zero[4] = {};
        context_->ClearUnorderedAccessViewFloat(flowUav_.get(), zero);
    }
    if (texSize.cx != texSize_.cx || texSize.cy != texSize_.cy) {
        texSize_ = texSize;
        MakeTexture(device_.get(), texSize.cx, texSize.cy, DXGI_FORMAT_R8G8B8A8_UNORM, out_, outView_, outUav_);
    }

    D3D11_MAPPED_SUBRESOURCE m;
    winrt::check_hresult(context_->Map(constants_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
    auto* c = static_cast<Constants*>(m.pData);
    *c = {region.left, region.top, rs.cx, rs.cy, std::max<LONG>(rs.cx / 4, 1), std::max<LONG>(rs.cy / 4, 1),
          blocks_.cx, blocks_.cy, range_, t, useFlow ? 1 : 0, 0.0005f,
          float(texSize.cx), float(texSize.cy), s16_.cx, s16_.cy, ghost_, 0, 0, 0};
    context_->Unmap(constants_.get(), 0);
    ID3D11Buffer* cbs[] = {constants_.get()};
    context_->CSSetConstantBuffers(0, 1, cbs);
}

static void Unbind(ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* views[6] = {};
    ID3D11UnorderedAccessView* uav = nullptr;
    ctx->CSSetShaderResources(0, 6, views);
    ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
}

void FastInterpolator::EstimateFlow(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, const RECT& region,
                                    SIZE texSize) {
    Prepare(region, texSize, 0, true);
    flowTimer_.Begin(context_.get());
    UINT qw = std::max<LONG>(regionSize_.cx / 4, 1), qh = std::max<LONG>(regionSize_.cy / 4, 1);

    context_->CSSetShader(down_.get(), nullptr, 0);
    ID3D11ShaderResourceView* src[] = {a};
    ID3D11UnorderedAccessView* uav = lumAUav_.get();
    context_->CSSetShaderResources(0, 1, src);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((qw + 7) / 8, (qh + 7) / 8, 1);
    src[0] = b;
    uav = lumBUav_.get();
    context_->CSSetShaderResources(0, 1, src);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((qw + 7) / 8, (qh + 7) / 8, 1);
    Unbind(context_.get());

    context_->CSSetShader(down16_.get(), nullptr, 0);
    src[0] = lumAView_.get();
    uav = lum16AUav_.get();
    context_->CSSetShaderResources(0, 1, src);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((s16_.cx + 7) / 8, (s16_.cy + 7) / 8, 1);
    Unbind(context_.get());
    src[0] = lumBView_.get();
    uav = lum16BUav_.get();
    context_->CSSetShaderResources(0, 1, src);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((s16_.cx + 7) / 8, (s16_.cy + 7) / 8, 1);
    Unbind(context_.get());

    context_->CSSetShader(match_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {lumAView_.get(), lumBView_.get(), a, b, lum16AView_.get(), lum16BView_.get()};
    uav = flowUav_.get();
    context_->CSSetShaderResources(0, 6, views);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((blocks_.cx + 7) / 8, (blocks_.cy + 7) / 8, 1);
    Unbind(context_.get());
    flowTimer_.End(context_.get());
}

ID3D11ShaderResourceView* FastInterpolator::Interpolate(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b,
                                                        float t, const RECT& region, SIZE texSize, bool useFlow) {
    Prepare(region, texSize, t, useFlow);
    interpTimer_.Begin(context_.get());
    context_->CSSetShader(interp_.get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {a, b, flowView_.get()};
    ID3D11UnorderedAccessView* uav = outUav_.get();
    ID3D11SamplerState* samplers[] = {linear_.get()};
    context_->CSSetShaderResources(0, 3, views);
    context_->CSSetSamplers(0, 1, samplers);
    context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    context_->Dispatch((regionSize_.cx + 7) / 8, (regionSize_.cy + 7) / 8, 1);
    Unbind(context_.get());
    interpTimer_.End(context_.get());
    return outView_.get();
}

FastInterpolator::FlowStats FastInterpolator::ReadFlowStats() {
    FlowStats stats;
    if (!flow_) return stats;
    context_->CopyResource(flowReadback_.get(), flow_.get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(flowReadback_.get(), 0, D3D11_MAP_READ, 0, &m))) return stats;
    std::vector<std::pair<float, float>> v;
    int bad = 0;
    for (LONG y = 0; y < blocks_.cy; ++y) {
        auto* row = reinterpret_cast<const DirectX::PackedVector::HALF*>(static_cast<const BYTE*>(m.pData) + y * m.RowPitch);
        for (LONG x = 0; x < blocks_.cx; ++x) {
            v.push_back({DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4]),
                         DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + 1])});
            if (DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + 2]) > 0.055f) ++bad;  // matches Interp's fallback
        }
    }
    if (!v.empty()) stats.fallback = float(bad) / v.size();
    context_->Unmap(flowReadback_.get(), 0);

    // Most common vector (rounded to whole pixels), then the average of all blocks within 1 px of it.
    std::map<std::pair<long, long>, int> counts;
    for (auto& p : v) ++counts[{std::lround(p.first), std::lround(p.second)}];
    std::pair<long, long> mode{0, 0};
    int bestCount = -1;
    for (auto& [key, n] : counts)
        if (n > bestCount) { bestCount = n; mode = key; }
    double sx = 0, sy = 0;
    int nearCount = 0;
    for (auto& p : v)
        if (std::fabs(p.first - mode.first) <= 1 && std::fabs(p.second - mode.second) <= 1) {
            sx += p.first;
            sy += p.second;
            ++nearCount;
        }
    stats.blocks = int(v.size());
    if (nearCount) {
        stats.vx = float(sx / nearCount);
        stats.vy = float(sy / nearCount);
        stats.share = float(nearCount) / v.size();
    }
    return stats;
}
