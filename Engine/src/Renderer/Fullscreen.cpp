#include "Engine/Renderer/Fullscreen.h"

namespace SE {

Rhi::PipelinePtr CreateFullscreenPipeline(Rhi::Device& device, const char* shader,
                                          std::vector<std::pair<std::string, std::string>> defines,
                                          Rhi::Format target, const Rhi::BlendState& blend)
{
    Rhi::GraphicsPipelineDesc desc;
    desc.vertex          = { shader, "VS_Main", defines };
    desc.pixel           = { shader, "PS_Main", std::move(defines) };
    desc.blend[0]        = blend;
    desc.colorFormats[0] = target;
    desc.name            = shader;
    return device.CreatePipeline(desc);
}

void DrawFullscreen(Rhi::CommandList& commands, const Rhi::PipelinePtr& pipeline, const Rhi::TextureView& target,
                    const Rhi::Bindings& bindings, Rhi::LoadOp load)
{
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ target, load });
    commands.BeginRenderPass(pass);
    commands.SetPipeline(pipeline);
    commands.SetBindings(bindings);
    commands.Draw(6);
    commands.EndRenderPass();
}

void DrawFullscreen(Rhi::CommandList& commands, const Rhi::PipelinePtr& pipeline, RenderTarget& target,
                    const Rhi::Bindings& bindings, Rhi::LoadOp load)
{
    target.To(commands, Rhi::State::RenderTarget);
    DrawFullscreen(commands, pipeline, Rhi::TextureView(target.GetTexture()), bindings, load);
}

} // namespace SE
