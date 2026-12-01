#pragma once

// 名前つきテクスチャのデバッグ表示のパス
//
// 描画のグラフに名前で公開されたテクスチャを 1 枚選び、最後の出力（PresentationColor）へ
// 全画面で RGB・ヒートマップ・ベクトルの色相のどれかを描く。
// 統計が有効な構成（NORVES_ENABLE_STATS。Debug・RelWithDebInfo）だけに存在し、Release の Core には入らない。

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Rendering/DebugOverlay.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/RenderGraph/RenderGraphTypes.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    struct ViewRenderContext;

    /**
     * @brief 名前つきテクスチャを最後の出力の前に全画面で重ねる検証表示
     *
     * 遅延描画では Upscale の後、パストレースでは ToneMapping の後に置き、選択があるフレームだけグラフに登録する。
     * 前のパスがテクスチャとして公開した名前を確かめ、TryReadTexture で選択元を読む。
     * PresentationColor が未公開か選択元と同じ資源なら、画面の大きさで別のテクスチャを作って PresentationColor として公開する。
     * 符号なし整数のテクスチャには専用のフラグメントシェーダーを使う。
     * 未公開の名前・バッファの名前・標本にできない形式（ステンシル付き・2D でないなど）では描画を見送り、
     * 選択ごとに 1 回だけログに出す。
     * 定数と記述子セットはフレームの持ち主（ViewRenderContext::FrameResources）から借りる。
     */
    class DebugOverlayPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        DebugOverlayPass() = default;
        ~DebugOverlayPass() override;

        const char* GetName() const override { return "DebugOverlayPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        /**
         * @brief このフレームの選択を渡す（RenderThread。SceneView が View::Render の前に呼ぶ）
         *
         * 前と違う選択なら、描けない理由のログの「1 回だけ」を数え直す。
         */
        void SetSelection(const DebugOverlaySelection& selection);

    private:
        // 両方のパイプラインで共通の頂点シェーダー・記述子セットのレイアウト・サンプラーを用意する
        bool EnsureShaders(const ViewRenderContext& context);
        // 描き先に合わせてレンダーパスとフレームバッファを用意する
        bool PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target);
        // 選択元の形式に合うフラグメントシェーダーと描画パイプラインを用意する
        RHI::PipelinePtr PreparePipeline(const ViewRenderContext& context, bool bUnsignedInteger);
        // 今の選択で描けない理由を 1 回だけログに出す
        void LogProblemOnce(const char* key, const char* reason);

        DebugOverlaySelection m_Selection;
        bool m_bProblemLogged = false;
        bool m_bShadersTried = false;
        bool m_bFragmentShaderTried = false;
        bool m_bFragmentShaderUintTried = false;

        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_FragmentShader;
        RHI::ShaderPtr m_FragmentShaderUint;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::SamplerPtr m_Sampler;
        RHI::Format m_ColorFormat = RHI::Format::UNKNOWN;
        bool m_bRenderPassClearsTarget = false;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::PipelinePtr m_PipelineUint;
        RHI::FramebufferPtr m_Framebuffer;

        bool m_bClearTarget = false;
        RGResourceHandle m_PresentationColorHandle;
        RGTextureHandle m_SourceHandle;
    };

} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
