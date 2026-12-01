#pragma once

// 名前つきテクスチャのデバッグ表示のパス
//
// 描画のグラフに名前で公開されたテクスチャを 1 枚選び、SceneView の後段の束の Upscale の後・DebugDraw の前に、
// 最後の出力（PresentationColor）へ全画面で RGB・ヒートマップ・ベクトルの色相のどれかで上書きする。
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
     * SceneView が後段の束へ「無効」で足し、選択があるフレームだけ有効にする（無効のパスは View がグラフに登録しないので、
     * 選ばないフレームは描画の結果も GPU の時間も選ばないときと同じ）。
     * 選んだ名前は、RenderGraph::HasNamedTexture・ForEachNamedTexture で「このパスより前に宣言されたパスがテクスチャとして
     * 公開したか」を先に確かめてから TryReadTexture で読む（バッファの名前を TryReadTexture に渡すとグラフ全体がエラーになるため）。
     * 公開されていない名前・バッファの名前・描き先と同じ資源・標本にできない形式（整数・ステンシル付き・2D でない）では
     * 何も描かず、選択ごとに 1 回だけログに出す。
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
        // シェーダー・記述子セットのレイアウト・サンプラーを用意する（初めて選ばれたときに 1 回）
        bool EnsureShaders(const ViewRenderContext& context);
        // 描き先の形式・大きさに合わせてレンダーパス・パイプライン・フレームバッファを用意する
        bool PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target);
        // 今の選択で描けない理由を 1 回だけログに出す
        void LogProblemOnce(const char* key, const char* reason);

        DebugOverlaySelection m_Selection;
        bool m_bProblemLogged = false;
        bool m_bShadersTried = false;

        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_FragmentShader;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::SamplerPtr m_Sampler;
        RHI::Format m_ColorFormat = RHI::Format::UNKNOWN;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::FramebufferPtr m_Framebuffer;

        RGResourceHandle m_PresentationColorHandle;
        RGTextureHandle m_SourceHandle;
    };

} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
