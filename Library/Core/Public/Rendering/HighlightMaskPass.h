// タグの付いた不透明・半透明のメッシュを輪郭用のマスクに描く。
#pragma once

#include "Rendering/DynamicUniformAllocator.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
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
            RHI::PipelinePtr VisibleOnly;
            RHI::PipelinePtr IncludeOccluded;
        };

        bool PrepareTargets(RenderGraphResources& resources, RHI::IDevice& device);
        RHI::PipelinePtr GetPipeline(ViewRenderContext& context, bool bSkinned);

        RGTextureHandle m_Mask;
        RGTextureHandle m_Depth;
        bool m_bOccludedVisible = false;
        RHI::RenderPassPtr m_RenderPass;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::ShaderPtr m_FragmentShader;
        MeshProgram m_Mesh;
        MeshProgram m_Skinned;
    };
}
