#pragma once

#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"

namespace NorvesLib::Core::Rendering
{
    /** @brief 最終解像度の画像へカメラの黒帯とフェードを重ねるパス。 */
    class LetterboxPass : public IViewPass, public IRenderGraphPass
    {
    public:
        const char* GetName() const override { return "LetterboxPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

    private:
        bool PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target);

        RGResourceHandle m_PresentationColorHandle;
        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_FragmentShader;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::Format m_ColorFormat = RHI::Format::UNKNOWN;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::FramebufferPtr m_Framebuffer;
    };
}
