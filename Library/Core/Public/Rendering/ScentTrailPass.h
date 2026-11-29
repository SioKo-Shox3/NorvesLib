// 嗅いでいる間だけ、トーンマップ後の色へ地面沿いの匂いの帯を明暗差で描く。
#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"

namespace NorvesLib::Core::Rendering
{
    class RenderExtensionRegistry;

    class ScentTrailPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        ScentTrailPass();
        ~ScentTrailPass() override;

        /** パス名 ScentTrailPass を返す。 */
        const char* GetName() const override;
        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

    private:
        RHI::SamplerPtr m_PointSampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RGTextureHandle m_InputColor;
        RGTextureHandle m_Depth;
        RGTextureHandle m_OutputColor;
    };

    /** 拡張の登録表のファクトリ。context は使わない。 */
    Container::TUniquePtr<IViewPass> CreateScentTrailPass(void* context);

    /** kScentTrailExtensionName を PostTonemap の VignettePass の後、FXAAPass の前に登録する。 */
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry);
} // 名前空間 NorvesLib::Core::Rendering
