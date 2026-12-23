#pragma once
#include <string>
#include <utility>
#include <vector>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Pipeline of a shader built on Fullscreen.hlsli. Null (logged) when it does not compile.
Rhi::PipelinePtr CreateFullscreenPipeline(Rhi::Device& device, const char* shader,
                                          std::vector<std::pair<std::string, std::string>> defines,
                                          Rhi::Format target, const Rhi::BlendState& blend = {});

// Covers all of `target`, which is in State::RenderTarget, in a render pass of its own.
void DrawFullscreen(Rhi::CommandList& commands, const Rhi::PipelinePtr& pipeline, const Rhi::TextureView& target,
                    const Rhi::Bindings& bindings, Rhi::LoadOp load = Rhi::LoadOp::Discard);
// The same, bringing the target into that state first.
void DrawFullscreen(Rhi::CommandList& commands, const Rhi::PipelinePtr& pipeline, RenderTarget& target,
                    const Rhi::Bindings& bindings, Rhi::LoadOp load = Rhi::LoadOp::Discard);

} // namespace SE
