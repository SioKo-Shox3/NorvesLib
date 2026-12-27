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
     * 描けない理由はフレームの報告（GetReport）として返し、警告は RenderingCoordinator の DebugOverlayProblemLog が全ビューをまとめて出す。
     * 選択中に一覧を求められたときは Declare の頭で、入力として読める名前を写す。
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

        /** @brief このフレームの選択と入力名を集めるかを受け取り、報告と名前の一覧を初期化する */
        void BeginFrame(const DebugOverlaySelection& selection, bool bCollectInputNames);

        /** @brief このフレームの描画の報告を返す */
        const DebugOverlayViewReport& GetReport() const { return m_Report; }

        /** @brief 入力として読める名前を集めていれば outNames へ移して true を返す */
        bool TakeInputTextureNames(Container::VariableArray<Container::String>& outNames);

    private:
        // 両方のパイプラインで共通の頂点シェーダー・記述子セットのレイアウト・サンプラーを用意する
        bool EnsureShaders(const ViewRenderContext& context);
        // 描き先に合わせてレンダーパスとフレームバッファを用意する
        bool PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target);
        // 選択元の形式に合うフラグメントシェーダーと描画パイプラインを用意する
        RHI::PipelinePtr PreparePipeline(const ViewRenderContext& context, bool bUnsignedInteger);
        // このフレームで描けない最初の理由を報告に残す
        void SetProblem(const char* key, const char* reason);

        DebugOverlaySelection m_Selection;
        DebugOverlayViewReport m_Report;
        bool m_bCollectInputNames = false;
        Container::VariableArray<Container::String> m_InputTextureNames;
        bool m_bInputTextureNamesCollected = false;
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
