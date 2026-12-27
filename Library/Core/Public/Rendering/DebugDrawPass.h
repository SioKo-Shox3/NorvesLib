#pragma once

#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"
#include <cstdint>

namespace NorvesLib::RHI
{
    class IDevice;
    class ITexture;
} // namespace NorvesLib::RHI

namespace NorvesLib::Core::Rendering
{
    /**
     * @brief デバッグの線を、Upscale の後の最終解像度の PresentationColor へ描くパス
     *
     * TAA のジッタを外したカメラで描き、TAA の履歴・FXAA・Upscale を通らない。遮蔽は、内部解像度の SceneDepth を
     * シェーダで読んで深度テスト（Less）と同じ比較で行う（内部解像度と画面解像度が違っても同じ経路）。
     *
     * フレームごとに書く頂点・定数・記述子セットは文脈の FrameResources（フレームの持ち主）から毎フレーム借り、
     * メンバには持たない（パスを書く人向けの約束は Docs/Architecture/FrameResources.md）。
     */
    class DebugDrawPass : public IViewPass, public IRenderGraphPass
    {
    public:
        DebugDrawPass() = default;
        ~DebugDrawPass() override;

        const char* GetName() const override { return "DebugDrawPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

    private:
        struct AttachmentSignature
        {
            RGAttachmentKind Kind = RGAttachmentKind::Color;
            RHI::Format Format = RHI::Format::UNKNOWN;
            RHI::AttachmentLoadOp LoadOp = RHI::AttachmentLoadOp::DontCare;
            RHI::AttachmentStoreOp StoreOp = RHI::AttachmentStoreOp::Store;
            RHI::ResourceState InitialState = RHI::ResourceState::Undefined;
            RHI::ResourceState FinalState = RHI::ResourceState::Undefined;
            RHI::ITexture* Target = nullptr;
            uint32_t Width = 0;
            uint32_t Height = 0;
            bool bDepthReadOnly = false;
        };

        struct RenderPassSignature
        {
            AttachmentSignature PresentationColor;
            bool bValid = false;
        };

        bool PrepareResources(uint32_t width,
                              uint32_t height,
                              const RHI::TexturePtr& presentationColorTexture);
        bool AttachmentSignatureEquals(const AttachmentSignature& lhs,
                                       const AttachmentSignature& rhs) const;
        bool RenderPassSignatureEquals(const RenderPassSignature& lhs,
                                       const RenderPassSignature& rhs) const;
        RenderPassSignature CreateRenderPassSignature(uint32_t width,
                                                      uint32_t height,
                                                      const RHI::TexturePtr& presentationColorTexture) const;

        RHI::IDevice* m_Device = nullptr;
        RHI::ShaderPtr m_LineVertexShader;
        RHI::ShaderPtr m_LineFragmentShader;
        // 深度を無視して重ねる線のピクセルシェーダー（SceneDepth を読まない）
        RHI::ShaderPtr m_LineOverlayFragmentShader;
        RHI::RenderPassPtr m_RenderPass;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::PipelinePtr m_Pipeline;
        // 重ね描きのパイプライン（ピクセルシェーダーだけが m_Pipeline と違う）
        RHI::PipelinePtr m_OverlayPipeline;
        RHI::SamplerPtr m_PointSampler;
        RHI::TexturePtr m_PresentationColorTexture;
        // 共有の記述子セットのレイアウト（デバイスが同じ形に 1 つだけ作る。セットは毎フレーム借りる）
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RGResourceHandle m_PresentationColorHandle;
        RGResourceHandle m_SceneDepthHandle;
        RenderPassSignature m_RenderPassSignature;
        uint32_t m_CurrentWidth = 0;
        uint32_t m_CurrentHeight = 0;
    };

} // namespace NorvesLib::Core::Rendering
