// 嗅いでいる間だけ、トーンマップ後の色へ地面沿いの匂いの帯を明暗差で描く。
#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"
#include "Thread/Atomic.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    class RenderExtensionRegistry;

    /** 帯の全画面描画の記録。描画スレッドが書き、ゲームスレッドが読む。値は単調に増える。 */
    struct ScentTrailDrawFeedback
    {
        Thread::Atomic<uint64_t> RecordedDraws{0};            ///< 全画面描画コマンドを積んだ回数。
        Thread::Atomic<uint64_t> LastRecordedFrameNumber{0};  ///< 最後に積んだときのフレーム番号。
    };

    class ScentTrailPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        explicit ScentTrailPass(Container::TSharedPtr<ScentTrailDrawFeedback> feedback = nullptr);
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
        bool CreateResources(const ViewRenderContext& context);

        Container::TSharedPtr<ScentTrailDrawFeedback> m_Feedback;
        bool m_bResourceCreationFailed = false;
        RHI::SamplerPtr m_PointSampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RGTextureHandle m_InputColor;
        RGTextureHandle m_Depth;
        RGTextureHandle m_OutputColor;
    };

    /** context が null でなければ const TSharedPtr<ScentTrailDrawFeedback>* として読み、パスに写しを持たせる。 */
    Container::TUniquePtr<IViewPass> CreateScentTrailPass(void* context);

    /** kScentTrailExtensionName を PostTonemap の VignettePass の後、FXAAPass の前に登録する。
     *  feedback が指す共有ポインタは登録解除の反映まで有効に保ち、登録の後は書き換えない。
     *  パスは作られた時に共有ポインタを写して持つ。
     */
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry,
                                     const Container::TSharedPtr<ScentTrailDrawFeedback>* feedback = nullptr);
} // 名前空間 NorvesLib::Core::Rendering
