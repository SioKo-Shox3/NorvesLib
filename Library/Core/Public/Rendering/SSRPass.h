#pragma once

#include "IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include <algorithm>
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::Core::Rendering
{
    class GBufferPass;
    class LightingPass;

    /**
     * @brief SSRパス設定
     */
    struct SSRSettings
    {
        /** @brief 最大レイ距離 */
        float MaxDistance = 15.0f;

        /** @brief レイの厚み判定 */
        float Thickness = 0.3f;

        /** @brief 最大ステップ数 */
        float MaxSteps = 64.0f;

        /** @brief フェード開始距離 */
        float FadeStart = 8.0f;

        /** @brief フェード終了距離 */
        float FadeEnd = 15.0f;

        /** @brief 反射を弱め始める材質の粗さ（これ以下は粗さで弱めない） */
        float RoughnessFadeStart = 0.3f;

        /** @brief 反射が0になる材質の粗さ（Start から smoothstep でなめらかに弱める。これ以上は反射を足さない） */
        float RoughnessFadeEnd = 0.7f;

        /** @brief SSR強度 */
        float Intensity = 0.8f;

        /** @brief SSR有効/無効 */
        bool bEnabled = true;

        /** @brief 出力フォーマット */
        RHI::Format OutputFormat = RHI::Format::R16G16B16A16_FLOAT;
    };

    /**
     * @brief SSR（Screen-Space Reflections）パス
     *
     * LightingPassの直後、フォグ（VolumetricsPass）・半透明（ForwardPass）の前に配置し、減衰していない照明の色の上で
     * 置き換える。後のパスは "SSRSceneColor" があればそれへ重ねる。
     * スクリーンスペースでレイマーチングを行い、当たった画素では LightingPass が足した環境光の鏡面反射
     * （"LightingIndirectSpecular"）を、その反射率（"LightingSpecularReflectance"）を掛けた当たった先の色へ置き換える。
     * どちらかの入力が無いときは反射率0の既定のテクスチャを結び、何も足さない。
     * 標準経路では RenderGraph named resource 入力を読み取り、"SSRSceneColor" を graph output として公開する。
     * legacy/fallback bridge 経路でのみ SharedResourceRegistry の "SceneColor" を上書き/公開する。
     */
    class SSRPass : public IViewPass, public IRenderGraphPass
    {
    public:
        explicit SSRPass(const SSRSettings &settings = SSRSettings{});
        ~SSRPass() override;

        const char *GetName() const override { return "SSRPass"; }

        bool Initialize(ViewRenderContext &context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext &context) override;
        void Execute(ViewRenderContext &context) override;

        void Declare(RenderGraphBuilder &builder) override;
        void Execute(RenderGraphResources &resources, ViewRenderContext &context) override;

        /**
         * @brief Legacy bridge fallback 用のGBuffer参照を設定
         *
         * RenderGraph named resource が主経路です。未移行 bridge / fallback でのみ使用します。
         */
        void SetGBufferPass(const GBufferPass *gbufferPass) { m_GBufferPass = gbufferPass; }

        /**
         * @brief Legacy bridge fallback 用のLighting参照を設定
         *
         * RenderGraph named resource が主経路です。未移行 bridge / fallback でのみ使用します。
         */
        void SetLightingPass(const LightingPass *lightingPass) { m_LightingPass = lightingPass; }
        void SetEnabled(bool bEnabled) { m_Settings.bEnabled = bEnabled; }

        /**
         * @brief 反射の探索歩数の上限を 1〜256 に収めて設定する。
         * フレームの境目（GameThread と描画スレッドが止まっている間）に呼ぶ。
         */
        void SetMaxSteps(uint32_t maxSteps)
        {
            m_Settings.MaxSteps = static_cast<float>(std::clamp(maxSteps, 1u, 256u));
        }

        const SSRSettings &GetSettings() const { return m_Settings; }
        RGResourceHandle GetSceneColorHandle() const { return m_OutputHandle; }

    private:
        bool PrepareResources(uint32_t width,
                              uint32_t height,
                              const RHI::TexturePtr &outputTexture,
                              bool bUseRenderGraphInitialState);
        void ExecuteWithInputs(ViewRenderContext &context,
                               const RHI::TexturePtr &normalTex,
                               const RHI::TexturePtr &materialTex,
                               const RHI::TexturePtr &depthTex,
                               const RHI::TexturePtr &sceneColorTex,
                               const RHI::TexturePtr &indirectSpecularTex,
                               const RHI::TexturePtr &specularReflectanceTex,
                               bool bRegisterLegacyBridge);
        bool EnqueueEmptyNativePass(ViewRenderContext &context) const;

        SSRSettings m_Settings;

        // 出力テクスチャ
        RHI::TexturePtr m_OutputTexture;
        RGResourceHandle m_OutputHandle;
        RGResourceHandle m_GBufferNormalHandle;
        RGResourceHandle m_GBufferMaterialHandle;
        RGResourceHandle m_GBufferDepthHandle;
        RGResourceHandle m_SceneColorInputHandle;
        RGResourceHandle m_IndirectSpecularInputHandle;
        RGResourceHandle m_SpecularReflectanceInputHandle;
        // 環境光の鏡面反射・反射率の入力が無いときに結ぶ1×1の0（SSRは何も足さない）
        RHI::TexturePtr m_ZeroTexture;

        // パイプラインリソース
        RHI::RenderPassPtr m_RenderPass;
        RHI::FramebufferPtr m_Framebuffer;
        RHI::PipelinePtr m_Pipeline;
        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_FragmentShader;
        RHI::SamplerPtr m_LinearSampler;
        RHI::SamplerPtr m_PointSampler;
        // 共有の記述子セットのレイアウト（定数と記述子セットは Execute ごとにフレームの持ち主から借りる）
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        // 持ち主の無い文脈（RenderingCoordinator を通さない検査）で作った使い回さない定数と記述子セット。
        // 提出の完了を知る手段が無いので、パスを手放すまで持つ
        VariableArray<RHI::BufferPtr> m_UnownedBuffers;
        VariableArray<RHI::DescriptorSetPtr> m_UnownedDescriptorSets;

        // デバイス参照
        RHI::IDevice *m_Device = nullptr;
        const GBufferPass *m_GBufferPass = nullptr;
        const LightingPass *m_LightingPass = nullptr;

        // 現在のサイズ
        uint32_t m_CurrentWidth = 0;
        uint32_t m_CurrentHeight = 0;
        bool m_bLegacyInputFallbackActive = false;
        bool m_bRenderPassUsesRenderGraphInitialState = false;
        RHI::ITexture *m_FramebufferOutputTexture = nullptr;
    };

} // namespace NorvesLib::Core::Rendering
