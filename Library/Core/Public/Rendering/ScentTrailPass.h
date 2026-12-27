// 嗅いでいる間だけ、トーンマップ後の色へ地面沿いの匂いの帯を明暗差で描く。
#pragma once

#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Thread/Atomic.h"
#include <cstdint>
#endif

namespace NorvesLib::Core::Rendering
{
    class RenderExtensionRegistry;

#if NORVES_BUILD_DEVELOPMENT
    /** 開発構成だけで使う帯の全画面描画の記録。描画スレッドが加算し、ゲームスレッドが読む。 */
    struct ScentTrailDrawFeedback
    {
        Thread::Atomic<uint64_t> RecordedDraws{0}; ///< 全画面描画コマンドを積んだ回数。
    };
#endif

    class ScentTrailPass final : public IViewPass, public IRenderGraphPass
    {
    public:
#if NORVES_BUILD_DEVELOPMENT
        explicit ScentTrailPass(Container::TSharedPtr<ScentTrailDrawFeedback> feedback = nullptr);
#else
        ScentTrailPass();
#endif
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

#if NORVES_BUILD_DEVELOPMENT
        Container::TSharedPtr<ScentTrailDrawFeedback> m_Feedback;
#endif
        bool m_bResourceCreationFailed = false;
        RHI::SamplerPtr m_PointSampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RGTextureHandle m_InputColor;
        RGTextureHandle m_Depth;
        RGTextureHandle m_OutputColor;
    };

    /** 帯の描画パスを生成する。開発構成では context が指す描画回数記録用の共有ポインタを、渡された場合にパスへコピーする。 */
    Container::TUniquePtr<IViewPass> CreateScentTrailPass(void* context);

    /** kScentTrailExtensionName を PostTonemap の VignettePass の後、FXAAPass の前に登録する。
     *  描画回数の記録は開発構成だけで行う。feedback を渡した場合は、その共有ポインタを登録解除の反映まで有効に保ち、登録の後は書き換えない。
     *  パスは作られた時に共有ポインタを写して持つ。
     */
#if NORVES_BUILD_DEVELOPMENT
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry,
                                     const Container::TSharedPtr<ScentTrailDrawFeedback>* feedback = nullptr);
#else
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry);
#endif
} // 名前空間 NorvesLib::Core::Rendering
