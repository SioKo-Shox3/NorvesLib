// メッシュと MegaGeometry のタグと深度を輪郭用に描く。
#pragma once

#include "Rendering/DynamicUniformAllocator.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
    class MegaGeometryPass;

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

        void SetMegaGeometryPass(MegaGeometryPass* pass) { m_MegaGeometryPass = pass; }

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

        struct MaskUniform;
        struct MegaDraw;
        struct DrawList;

        struct MaskRenderPasses
        {
            RHI::RenderPassPtr ClearFinal;
            RHI::RenderPassPtr ClearIntermediate;
            RHI::RenderPassPtr LoadIntermediate;
            RHI::RenderPassPtr LoadFinal;
        };

        struct MegaProgram
        {
            RHI::DescriptorSetLayoutPtr ComputeLayout;
            RHI::DescriptorSetLayoutPtr DrawLayout;
            RHI::PipelinePtr ArgsPipeline;
            RHI::PipelinePtr SelectPipeline;
            RHI::ShaderPtr VertexShader;
            RHI::PipelinePtr OneSidedPipeline;
            RHI::PipelinePtr TwoSidedPipeline;
            RHI::BufferPtr Commands;
            RHI::BufferPtr Counts;
            RHI::BufferPtr Args;
        };

        void DeclareTargets(RenderGraphBuilder& builder);
        bool PrepareTargets(RenderGraphResources& resources, RHI::IDevice& device, const RHI::TexturePtr& sceneDepth);
        RHI::PipelinePtr GetPipeline(ViewRenderContext& context, bool bSkinned);

        bool PrepareMegaPipelines(ViewRenderContext& context, const MegaDraw& draw);
        bool PrepareMegaResources(ViewRenderContext& context, const RHI::TexturePtr& sceneDepth,
                                  const MaskUniform& frame, MegaDraw& draw);
        bool PrepareGroupPasses(RHI::IDevice& device, size_t groupCount);
        MegaDraw PrepareMega(ViewRenderContext& context, const RHI::TexturePtr& sceneDepth, const MaskUniform& frame);
        bool SelectMegaGroup(RHI::ICommandList& commands, const MegaDraw& draw, size_t groupIndex) const;
        void RecordMegaDraws(RHI::ICommandList& commands, const MegaDraw& draw, size_t groupIndex) const;
        void RecordPasses(ViewRenderContext& context, const DrawList& draws) const;
        void RestoreMegaBuffers(RHI::ICommandList& commands, const MegaDraw& draw, RHI::ResourceState outputState) const;

        RGTextureHandle m_Mask;
        RGTextureHandle m_Depth;
        RGTextureHandle m_SceneDepth;
        bool m_bOccludedVisible = false;
        MaskRenderPasses m_RenderPasses;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::ShaderPtr m_FragmentShader;
        RHI::SamplerPtr m_PointSampler;
        MeshProgram m_Mesh;
        MeshProgram m_Skinned;
        MegaGeometryPass* m_MegaGeometryPass = nullptr;
        bool m_bHasMegaTargets = false;
        MegaProgram m_Mega;
    };
}
