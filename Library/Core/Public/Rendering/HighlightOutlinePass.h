// トーンマップ後の画像に、マスクで指定した物の輪郭を描く。
#pragma once

#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"

namespace NorvesLib::Core::Rendering
{
    class HighlightOutlinePass final : public IViewPass, public IRenderGraphPass
    {
    public:
        const char* GetName() const override { return "HighlightOutlinePass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        // 入出力は RenderGraph だけで受け渡す。
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        // 出力はレンダーパスの終了時に宣言どおり ShaderResource へ移る。
        bool DeclaresAllLayoutChanges() const override { return true; }
        RGRecordPolicy GetRecordPolicy() const override;
        void PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context) override;

    private:
        bool PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& output);

        RGTextureHandle m_Color;
        RGTextureHandle m_Mask;
        RGTextureHandle m_HighlightDepth;
        // このフレームに輪郭を宣言したときだけ有効。
        RGTextureHandle m_Output;

        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_FragmentShader;
        RHI::SamplerPtr m_LinearSampler;
        RHI::SamplerPtr m_PointSampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::Format m_OutputFormat = RHI::Format::UNKNOWN;
    };
}
