#pragma once
// Compares two frames on the GPU and reports how much of the picture changed.
// Used to drop the repeated frames a 30 fps game produces in a 60 fps stream.
#include <d3d11.h>
#include <winrt/base.h>

class DuplicateDetector {
public:
    explicit DuplicateDetector(ID3D11Device* device);

    // Fraction (0..1) of sampled pixels in `region` whose colour changed by more than a small amount.
    // Small differences are ignored so video-compression noise doesn't count as motion.
    float ChangedFraction(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, const RECT& region);

    // Same comparison, plus the average colour difference (0..1) over the sampled pixels.
    struct Result {
        float changed, meanAbs;
    };
    Result Compare(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, const RECT& region);

private:
    static constexpr int kStep = 2;  // sample every 2nd pixel in x and y
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11ComputeShader> shader_;
    winrt::com_ptr<ID3D11Buffer> constants_;
    winrt::com_ptr<ID3D11Buffer> counter_;
    winrt::com_ptr<ID3D11UnorderedAccessView> counterView_;
    winrt::com_ptr<ID3D11Buffer> readback_;
};
