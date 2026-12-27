// レイトレーシングによる方向光ハードシャドウの生成を担当する。
#pragma once

#include "Container/Containers.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct ViewRenderContext;

    class RayTracingShadowPass
    {
    public:
        RayTracingShadowPass();
        ~RayTracingShadowPass();

        bool Execute(ViewRenderContext& context,
                     const RHI::TexturePtr& depthTexture,
                     const RHI::TexturePtr& normalTexture,
                     bool bEnabled,
                     RHI::TexturePtr& outVisibilityTexture);
        void Shutdown();

    private:
        struct FrameResources
        {
            uint32_t FrameIndex = UINT32_MAX;
            uint32_t ViewId = UINT32_MAX;
            uint32_t ViewportId = UINT32_MAX;
            uint32_t Width = 0;
            uint32_t Height = 0;
            RHI::TexturePtr VisibilityTexture;
            RHI::ResourceState VisibilityState = RHI::ResourceState::Undefined;
        };

        struct BufferRange
        {
            RHI::BufferPtr Buffer;
            uint32_t Offset = 0u;
            uint32_t Size = 0u;
        };

        bool EnsurePipeline(ViewRenderContext& context);
        RHI::PipelinePtr CreatePipeline(RHI::IDevice& device, const RHI::ShaderPtr& anyHitShader,
                                        bool bUpdateAfterBind = false) const;
        bool TryCreateUpdateAfterBindPipeline(ViewRenderContext& context);
        bool SwitchAlphaClipToFallback(ViewRenderContext& context);
        template <typename T>
        BufferRange UploadFrameData(ViewRenderContext& context, const T* data, uint64_t count);
        RHI::DescriptorSetPtr BorrowDescriptorSet(ViewRenderContext& context,
                                                  const RHI::DescriptorSetLayoutPtr& layout,
                                                  const RHI::DescriptorSetDesc& desc);
        bool EnsureAlphaClipResources(ViewRenderContext& context);
        bool DisableAlphaClip(const char* reason);
        FrameResources* FindOrCreateFrameResources(ViewRenderContext& context,
                                                   uint32_t width,
                                                   uint32_t height);

        // レイアウトとその記述は再利用し、記述子セットは Execute ごとに確保する。
        RHI::PipelinePtr m_Pipeline;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::DescriptorSetDesc m_DescriptorSetDesc;
        RHI::PipelinePtr m_AlphaClipPipeline;
        RHI::DescriptorSetLayoutPtr m_AlphaClipDescriptorSetLayout;
        RHI::DescriptorSetDesc m_AlphaClipDescriptorSetDesc;
        RHI::ShaderPtr m_RayGenerationShader;
        RHI::ShaderPtr m_MissShader;
        RHI::ShaderPtr m_ClosestHitShader;
        RHI::SamplerPtr m_Sampler;
        RHI::SamplerPtr m_MaterialSampler;
        RHI::TexturePtr m_DefaultWhiteTexture;
        Container::VariableArray<FrameResources> m_FrameResources;
        // フレームの持ち主がいない文脈で作った定数バッファとインスタンス表。
        // 提出の完了を知る手段がないため、パスを手放す（Shutdown）まで保持する。
        Container::VariableArray<RHI::BufferPtr> m_UnownedBuffers;
        // 持ち主のいない文脈で作った不透明用と切り抜き用（印付き・印なし）の記述子セットも Shutdown まで保持する。
        Container::VariableArray<RHI::DescriptorSetPtr> m_UnownedDescriptorSets;
        bool m_bPipelineAttempted = false;
        bool m_bPipelineUnavailable = false;
        bool m_bAlphaClipUnavailable = false;
        bool m_bAlphaClipUpdateAfterBind = false;
        bool m_bFailureReported = false;
        bool m_bAlphaTextureOverflowReported = false;
    };
}
