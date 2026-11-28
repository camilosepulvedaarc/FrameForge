#pragma once
// AMD FSR 1 on the GPU: upscales a frame to the size it's shown at (EASU), then sharpens it (RCAS).
// Works from a single finished image, so it suits a video stream (unlike DLSS / FSR 2-4).
#include <windows.h>
#include <d3d11.h>
#include <cstdint>
#include <string>
#include <winrt/base.h>

class Fsr1 {
public:
    Fsr1(ID3D11Device* device, const std::wstring& shaderDir);

    // Upscales `region` of the input to outW x outH (or only sharpens, if that isn't larger) and returns the result.
    // amount: 0 = no sharpening .. 1 = AMD's maximum (linear). `outSize` receives the result's size.
    // Returns nullptr when there is nothing to do (no upscale, amount 0): draw the input as it is.
    ID3D11ShaderResourceView* Run(ID3D11ShaderResourceView* input, RECT region, SIZE inputSize, UINT outW, UINT outH,
                                  float amount, SIZE* outSize);
    double GpuMs() const { return gpuMs_; }
    uint64_t Runs() const { return runs_; }  // bumped by every Run (its output textures are rewritten)
    void SetDenoise(bool on) { denoise_ = on; }  // AMD's noise-aware sharpening variant
    // The input is an in-between frame whose alpha marks double-image pixels: sharpen those less.
    void SetMaskGhosts(bool on) { maskGhosts_ = on; }
    void SetDeband(bool on) { debandOn_ = on; }  // smooth compression banding before upscaling/sharpening

private:
    void Ensure(winrt::com_ptr<ID3D11Texture2D>& tex, winrt::com_ptr<ID3D11ShaderResourceView>& srv,
                winrt::com_ptr<ID3D11UnorderedAccessView>& uav, SIZE& size, UINT w, UINT h,
                DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM);
    void Dispatch(ID3D11ComputeShader* cs, ID3D11ShaderResourceView* in, ID3D11UnorderedAccessView* out,
                  const UINT (&con)[20], UINT w, UINT h, UINT tile = 16);  // tile: pixels per thread group side

    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11ComputeShader> easu_, rcas_, rcasDenoise_, deband_;
    bool denoise_ = false, maskGhosts_ = false, debandOn_ = false;
    winrt::com_ptr<ID3D11Texture2D> dbTex_;
    winrt::com_ptr<ID3D11ShaderResourceView> dbSrv_;
    winrt::com_ptr<ID3D11UnorderedAccessView> dbUav_;
    SIZE dbSize_{};
    uint64_t runs_ = 0;
    winrt::com_ptr<ID3D11Buffer> constants_;
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11Texture2D> upTex_, outTex_;
    winrt::com_ptr<ID3D11ShaderResourceView> upSrv_, outSrv_;
    winrt::com_ptr<ID3D11UnorderedAccessView> upUav_, outUav_;
    SIZE upSize_{}, outSize_{};
    winrt::com_ptr<ID3D11Query> disjoint_, begin_, end_;
    bool pending_ = false;
    double gpuMs_ = 0;
};
