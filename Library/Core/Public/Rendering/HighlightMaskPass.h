// 不透明・半透明のメッシュのタグと深度を輪郭用に描く。
#pragma once

#include "Rendering/DynamicUniformAllocator.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
    /// ジッタを外した投影で、画素ごとに最も手前の対象のタグと深度を残す。
    class HighlightMaskPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        const char* GetName() const override { return "HighlightMaskPass"; }
        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        // 描画先は RenderGraph から受け取る。
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;
        bool DeclaresAllLayoutChanges() const override { return true; }

    private:
        struct MeshProgram
        {
            DynamicUniformAllocator Uniforms;
            RHI::ShaderPtr VertexShader;
            RHI::PipelinePtr Pipeline;
        };

        bool PrepareTargets(RenderGraphResources& resources, RHI::IDevice& device, const RHI::TexturePtr& sceneDepth);
        RHI::PipelinePtr GetPipeline(ViewRenderContext& context, bool bSkinned);

        RGTextureHandle m_Mask;
        RGTextureHandle m_Depth;
        RGTextureHandle m_SceneDepth;
        bool m_bOccludedVisible = false;
        RHI::RenderPassPtr m_RenderPass;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::ShaderPtr m_FragmentShader;
        RHI::SamplerPtr m_PointSampler;
        MeshProgram m_Mesh;
        MeshProgram m_Skinned;
    };
}
