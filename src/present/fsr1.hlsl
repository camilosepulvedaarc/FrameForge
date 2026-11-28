// AMD FidelityFX Super Resolution 1 (MIT licence, third_party/fsr1): EASU upscale + RCAS sharpen.
// Two compute entry points; the shading code is AMD's, unchanged. Compiled at runtime by Fsr1.
// Const0-3: AMD's constants. Const4.x = 1: add a fixed dither when writing the final 8-bit picture (after
// deband, whose smooth ramps would otherwise be cut back into 1/255 steps and then sharpened).
cbuffer Constants : register(b0) { uint4 Const0; uint4 Const1; uint4 Const2; uint4 Const3; uint4 Const4; };
SamplerState samLinearClamp : register(s0);
Texture2D<float4> InputTexture : register(t0);
RWTexture2D<float4> OutputTexture : register(u0);

#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return InputTexture.GatherRed(samLinearClamp, p, int2(0, 0)); }
AF4 FsrEasuGF(AF2 p) { return InputTexture.GatherGreen(samLinearClamp, p, int2(0, 0)); }
AF4 FsrEasuBF(AF2 p) { return InputTexture.GatherBlue(samLinearClamp, p, int2(0, 0)); }

#define FSR_RCAS_F 1
// RCAS only. Const1.xy: where the picture starts inside the input texture (the crop). Const1.z: picture
// width | height << 16; reads stay inside it, so the edge pixels never mix in what's outside the crop.
// Const1.w = 1: an in-between frame whose alpha marks double-image pixels (see RcasOne).
AF4 FsrRcasLoadF(ASU2 p) {
    ASU2 last = ASU2(Const1.z & 0xFFFFu, Const1.z >> 16) - 1;
    return InputTexture.Load(int3(clamp(p, ASU2(0, 0), last) + ASU2(Const1.xy), 0));
}
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}

#include "ffx_fsr1.h"

// Fixed pseudo-random number per pixel (0..1): the same every frame, so dither and deband never shimmer.
float DebandHash(uint2 p) {
    uint h = p.x * 1973u + p.y * 9277u + 89173u;
    h = (h << 13) ^ h;
    h = h * (h * h * 15731u + 789221u) + 1376312589u;
    return float(h & 0xFFFFFFu) / 16777216.0;
}
float3 Dither(float3 c, uint2 pos) {
    return Const4.x != 0u ? c + (DebandHash(pos + 101u) - 0.5) / 255.0 : c;
}
void EasuOne(AU2 pos) {
    AF3 c;
    FsrEasuF(c, pos, Const0, Const1, Const2, Const3);
    OutputTexture[pos] = AF4(Dither(c, pos), 1);
}
[numthreads(64, 1, 1)]
void Easu(uint3 lt : SV_GroupThreadID, uint3 wg : SV_GroupID) {
    AU2 gxy = ARmp8x8(lt.x) + AU2(wg.x << 4u, wg.y << 4u);
    EasuOne(gxy); gxy.x += 8u; EasuOne(gxy); gxy.y += 8u; EasuOne(gxy); gxy.x -= 8u; EasuOne(gxy);
}

void RcasOne(AU2 pos) {
    AF3 c;
    FsrRcasF(c.r, c.g, c.b, pos, Const0);
    if (Const1.w != 0u) {  // don't sharpen double images (both edges would get a halo)
        AF4 centre = FsrRcasLoadF(ASU2(pos));
        c = lerp(centre.rgb, c, centre.a);
    }
    OutputTexture[pos] = AF4(Dither(c, pos), 1);
}
// ---- Deband: smooths the steps ("bands") video compression leaves in skies, smoke and dark gradients ----
// Const0.xy: where the picture starts in the input, Const0.zw: its size. Const1.x: threshold, Const1.y: radius
// (floats), Const1.z = 1: copy only (cuts the picture out into its own texture, so upscaling never reads pixels
// outside it). Each pixel looks at 4 pixels a short random distance away (a fixed pattern, so it doesn't
// shimmer); if all of them are within the threshold (a smooth area, no real detail), it takes their average.
// The output is 16-bit float, so the smooth ramp survives until the final 8-bit write adds the dither.
// Real detail and edges differ more and are kept.
float4 DebandLoad(int2 p) {
    p = clamp(p, int2(0, 0), int2(Const0.zw) - 1);
    return InputTexture.Load(int3(p + int2(Const0.xy), 0));
}
[numthreads(8, 8, 1)]
void Deband(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= Const0.zw)) return;
    int2 p = int2(id.xy);
    float thr = asfloat(Const1.x), radius = asfloat(Const1.y);
    float4 c = DebandLoad(p);
    if (Const1.z != 0u) {
        OutputTexture[id.xy] = c;
        return;
    }
    float a = DebandHash(id.xy) * 6.2831853;
    float r = radius * (0.5 + 0.5 * DebandHash(id.yx + 17u));
    int2 d = int2(round(float2(cos(a), sin(a)) * r));
    int2 e = int2(-d.y, d.x);
    float3 s1 = DebandLoad(p + d).rgb, s2 = DebandLoad(p - d).rgb, s3 = DebandLoad(p + e).rgb, s4 = DebandLoad(p - e).rgb;
    float3 m = max(max(abs(s1 - c.rgb), abs(s2 - c.rgb)), max(abs(s3 - c.rgb), abs(s4 - c.rgb)));
    float k = saturate((thr - max(m.r, max(m.g, m.b))) / (0.5 * thr));
    float3 o = lerp(c.rgb, (s1 + s2 + s3 + s4) * 0.25, k);
    OutputTexture[id.xy] = float4(o, c.a);  // alpha (the double-image mask) passes through
}

[numthreads(64, 1, 1)]
void Rcas(uint3 lt : SV_GroupThreadID, uint3 wg : SV_GroupID) {
    AU2 gxy = ARmp8x8(lt.x) + AU2(wg.x << 4u, wg.y << 4u);
    RcasOne(gxy); gxy.x += 8u; RcasOne(gxy); gxy.y += 8u; RcasOne(gxy); gxy.x -= 8u; RcasOne(gxy);
}
