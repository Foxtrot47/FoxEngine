// Built instead of DenoiserNrd.cpp with FOX_NRD=OFF.
#include "Engine/Renderer/Denoiser.h"

namespace SE {

struct Denoiser::Impl {};

Denoiser::Denoiser() = default;
Denoiser::~Denoiser() = default;
bool Denoiser::IsAvailable() { return false; }
bool Denoiser::Init(Rhi::Device&, Signal, uint32_t, uint32_t) { return false; }
void Denoiser::Release() {}
void Denoiser::ResetHistory() {}
Rhi::TexturePtr Denoiser::Denoise(Rhi::Device&, const Inputs&, DirectX::FXMMATRIX, DirectX::CXMMATRIX, DirectX::XMFLOAT2,
                                  uint32_t, float, float, bool)
{
    return nullptr;
}

} // namespace SE
