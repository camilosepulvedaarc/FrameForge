#pragma once
// Fast mode: block-matching motion estimation + motion-compensated in-between frames, all on the GPU.
//
// Motion convention: for each 32x32 block (full-size pixels) of frame B, F is the offset where the same
// content sits in frame A, so B(p) ~= A(p + F). F is in full-size texture pixels, and the block grid
// starts at the top-left of the source rectangle (after any crop).
#include <d3d11.h>
#include <winrt/base.h>

class FastInterpolator {
public:
    // searchPixels: how far to look for a match, in full-size pixels (searched coarse-to-fine).
    FastInterpolator(ID3D11Device* device, int searchPixels);

    // Estimates motion from frame A to frame B inside `region`.
    void EstimateFlow(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, const RECT& region, SIZE texSize);

    // Builds the frame at time t (0 = A, 1 = B) inside `region`. With useFlow=false it's a plain blend.
    // Returns a texture the same size as the input textures.
    ID3D11ShaderResourceView* Interpolate(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, float t,
                                          const RECT& region, SIZE texSize, bool useFlow);

    // Smart Blend: where the two frames differ a lot (fast motion), the plain blend shows a double image.
    // 0 = plain 50/50 everywhere .. 1 = show one frame there (no ghost). In between keeps a faint ghost.
    void SetGhostReduction(float amount) { ghost_ = amount; }

    // Debug: the most common motion vector and the share of blocks within 1 px of it.
    struct FlowStats {
        float vx = 0, vy = 0, share = 0;
        float fallback = 0;  // share of blocks with no good match (drawn as a plain blend)
        int blocks = 0;
    };
    FlowStats ReadFlowStats();

    // GPU time of the most recent motion estimate and in-between frame, in ms (measured with GPU timestamps).
    double FlowMs() const { return flowTimer_.ms; }
    double InterpMs() const { return interpTimer_.ms; }

private:
    // Times GPU work without stalling: each measurement is read back on the next Begin().
    struct GpuTimer {
        winrt::com_ptr<ID3D11Query> disjoint, begin, end;
        bool pending = false;
        double ms = 0;
        void Init(ID3D11Device* device);
        void Begin(ID3D11DeviceContext* ctx);
        void End(ID3D11DeviceContext* ctx);
    };
    GpuTimer flowTimer_, interpTimer_;

    struct Constants {
        int originX, originY, sizeX, sizeY;
        int qsizeX, qsizeY, blocksX, blocksY;
        int range;
        float t;
        int useFlow;
        float lambda;
        float texW, texH;
        int s16X, s16Y;
        float ghost, pad0, pad1, pad2;
    };
    float ghost_ = 0;
    void Prepare(const RECT& region, SIZE texSize, float t, bool useFlow);

    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11ComputeShader> down_, down16_, match_, interp_;
    winrt::com_ptr<ID3D11Buffer> constants_;
    winrt::com_ptr<ID3D11SamplerState> linear_;
    int range_;

    SIZE regionSize_{}, texSize_{}, blocks_{}, s16_{};
    winrt::com_ptr<ID3D11Texture2D> lumA_, lumB_, lum16A_, lum16B_, flow_, flowReadback_, out_;
    winrt::com_ptr<ID3D11ShaderResourceView> lumAView_, lumBView_, lum16AView_, lum16BView_, flowView_, outView_;
    winrt::com_ptr<ID3D11UnorderedAccessView> lumAUav_, lumBUav_, lum16AUav_, lum16BUav_, flowUav_, outUav_;
};
