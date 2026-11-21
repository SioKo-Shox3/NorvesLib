// ラスタの被写界深度。Wide の半解像度処理または Reference の全解像度探索で SceneColor をぼかす。
#pragma once

#include "Rendering/IViewPass.h"
#include "Rendering/PathTracingCamera.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/SceneProxy.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"

#include <cmath>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /** @brief 被写界深度の品質。 */
    enum class DepthOfFieldQuality : uint8_t
    {
        /** PT 参照との比較に使う全解像度の全探索。探索コストは半径の上限の 2 乗に比例する。 */
        Reference,
        /** 既定の品質。CoC の縮小、タイル最大値、Vogel 円板での収集、全解像度での合成の 4 パス。 */
        Wide
    };

    /** @brief Wide で半解像度の各画素から集める標本数の既定値。 */
    inline constexpr uint32_t DepthOfFieldWideDefaultSampleCount = 48u;
    /** @brief タイルの一辺の長さ（半解像度の画素）。 */
    inline constexpr uint32_t DepthOfFieldWideTileSize = 8u;

    /** @brief カメラが割合を指定しないときの CoC 半径の上限（入力画像の画素）。 */
    inline constexpr float DepthOfFieldMaxCocRadiusPixels = 16.0f;

    /** @brief Wide の標本数を 24、48、96 のうち最も近い値へ丸める。同距離なら小さい方を使う。 */
    inline uint32_t SnapDepthOfFieldWideSampleCount(uint32_t count)
    {
        if (count <= 36u)
        {
            return 24u;
        }
        return count <= 72u ? 48u : 96u;
    }

    /** @brief 画像の高さに対する割合から、入力画像の画素単位で CoC 半径の上限を求める。 */
    inline float ComputeDepthOfFieldMaxCocRadiusPixels(const CameraProxy& camera, uint32_t imageHeight)
    {
        const float fraction = camera.Cinematic.Bokeh.MaxCocRadiusFraction;
        if (!std::isfinite(fraction) || fraction <= 0.0f || imageHeight == 0u)
        {
            return DepthOfFieldMaxCocRadiusPixels;
        }
        return std::fmax(std::fmin(fraction, 0.25f) * static_cast<float>(imageHeight), 0.5f);
    }

    /** @brief 絞り羽根が 3 枚未満なら円板を表す 0 を返す。 */
    inline uint32_t ResolveDepthOfFieldBladeCount(const CameraProxy& camera)
    {
        const uint32_t count = camera.Cinematic.Bokeh.BladeCount;
        return count >= 3u ? count : 0u;
    }

    /**
     * @brief ラスタの被写界深度の薄レンズの値
     *
     * 焦点距離はカメラの撮像面の高さ（既定 24 mm）とFOVから求め（PTと同じ）、CoCの直径（出力画素）は
     * CocScale × |z - FocusDistance| / z（zは視線方向の深度）。PTはピントを合わせた像面の倍率で
     * 画角を1 - f/ピント距離倍に狭めるため、ラスタも同じ倍率で最終画像を拡大する（FilmScale）。
     * bFocusBreathing が false なら、PT の光線と同じく像面を焦点距離に固定する。FilmScale は 1 となり、
     * CocScale の分母にはピント距離を使う。
     */
    struct DepthOfFieldLens
    {
        bool bEnabled = false;
        float FocalLength = 0.0f;
        float FocusDistance = 0.0f;
        float CocScale = 0.0f;
        float FilmScale = 1.0f;
    };

    /**
     * @brief カメラの絞り・ピント距離から薄レンズの値を作る
     *
     * ピント距離が0（ピンホール）・焦点距離以下、f値が正でない、透視投影でない、画像の高さが0の
     * いずれかなら無効（被写界深度を掛けない）。
     */
    inline DepthOfFieldLens BuildDepthOfFieldLens(const CameraProxy& camera, uint32_t imageHeight)
    {
        DepthOfFieldLens lens;
        const float sensorHeight = CameraSensorHeightMeters(camera);
        const float focalLength = PathTracingCameraDetail::FocalLength(camera.FieldOfView, sensorHeight);
        if (imageHeight == 0u || camera.Projection != ProjectionType::Perspective ||
            focalLength <= 0.0f || !std::isfinite(camera.FocusDistance) ||
            camera.FocusDistance <= focalLength || !std::isfinite(camera.Aperture) ||
            camera.Aperture <= 0.0f)
        {
            return lens;
        }
        const float diameter = focalLength / camera.Aperture;
        const float focusDenominator = camera.Cinematic.Lens.bFocusBreathing
            ? camera.FocusDistance - focalLength : camera.FocusDistance;
        const float cocScale = diameter * focalLength / focusDenominator *
                               static_cast<float>(imageHeight) / sensorHeight;
        if (!std::isfinite(cocScale) || cocScale <= 0.0f)
        {
            return lens;
        }
        lens.bEnabled = true;
        lens.FocalLength = focalLength;
        lens.FocusDistance = camera.FocusDistance;
        lens.CocScale = cocScale;
        lens.FilmScale = ComputeFocusBreathingScale(camera, focalLength);
        return lens;
    }

    /** @brief 視線方向の深度zの点のCoCの直径（出力画素）。ComputePathTracingCocPixelsと同じ値になる。 */
    inline float ComputeDepthOfFieldCocPixels(const DepthOfFieldLens& lens, float viewDepth)
    {
        if (!lens.bEnabled || !std::isfinite(viewDepth) || viewDepth <= lens.FocalLength)
        {
            return 0.0f;
        }
        return lens.CocScale * std::abs(viewDepth - lens.FocusDistance) / viewDepth;
    }

    /**
     * @brief 深度から符号付き CoC を求め、近景と背景のぼけを SceneColor へ書き戻す。
     *
     * Wide（既定）は色と CoC を半解像度へ縮小し、タイルの最大半径を使って近景と背景を集め、
     * 全解像度で合成する。Wide の資源を用意できないフレームでは Reference を使う。
     * Reference では各画素のCoCの円板で散らした寄与を集め、中心へ届く標本のうち最も手前のCoCに近いものを前景、
     * 残りを背景に分ける。前景は散らした円板の被覆の和を不透明度として背景の上に重ね（前ボケの縁の
     * 半透明）、背景は正規化した平均で手前の面の後ろの穴を埋める。中心より奥の背景の広がりは中心のCoCまでに
     * 抑える（ピントの合った手前の物体へ奥のぼけが乗らない）。PTと同じ倍率の拡大はgatherの中で部分画素の
     * 位置へ写して掛け、結果をSceneColorへ書き戻す。カメラのピント距離が0（ピンホール）か、検証表示中は
     * 何もしない。
     */
    class DepthOfFieldPass : public IViewPass, public IRenderGraphPass
    {
    public:
        ~DepthOfFieldPass() override;

        const char* GetName() const override { return "DepthOfFieldPass"; }

        /** @brief 被写界深度の品質を設定する。 */
        void SetQuality(DepthOfFieldQuality quality) { m_Quality = quality; }
        /** @brief 設定された品質を返す。 */
        DepthOfFieldQuality GetQuality() const { return m_Quality; }

        /** @brief Wide の標本数を対応する値に丸めて設定する。 */
        void SetWideSampleCount(uint32_t count) { m_WideSampleCount = SnapDepthOfFieldWideSampleCount(count); }
        /** @brief 丸めた後の Wide の標本数を返す。 */
        uint32_t GetWideSampleCount() const { return m_WideSampleCount; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        /**
         * @brief sceneColor（RenderTarget状態）へ被写界深度を掛け、ShaderResource状態で返す
         *
         * sceneDepthはShaderResource状態の深度（0が手前、1が空）。R32_FLOATの色textureでもよい。
         * 被写界深度が無効なときや資源を作れないときはfalseを返し、sceneColorは変えずに
         * ShaderResource状態へ移す。
         */
        bool Apply(ViewRenderContext& context,
                   const RHI::TexturePtr& sceneColor,
                   const RHI::TexturePtr& sceneDepth);

    private:
        bool PrepareResources(const RHI::TexturePtr& sceneColor);
        bool PrepareWideResources(uint32_t width, uint32_t height);

        struct WideStage
        {
            RHI::RenderPassPtr RenderPass;
            RHI::FramebufferPtr Framebuffer;
            RHI::PipelinePtr Pipeline;

            bool Create(RHI::IDevice& device, const Container::VariableArray<RHI::TexturePtr>& targets,
                        const RHI::ShaderPtr& vertexShader, const RHI::ShaderPtr& pixelShader,
                        const RHI::DescriptorSetLayoutPtr& layout);
        };

        struct WideResources
        {
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            RHI::TexturePtr HalfColor;
            RHI::TexturePtr HalfCoc;
            RHI::TexturePtr TileMax;
            RHI::TexturePtr NearLayer;
            RHI::TexturePtr FarLayer;
            WideStage CocPass;
            WideStage TileMaxPass;
            WideStage GatherPass;
            RHI::PipelinePtr CompositePipeline;
        };

        DepthOfFieldQuality m_Quality = DepthOfFieldQuality::Wide;
        uint32_t m_WideSampleCount = DepthOfFieldWideDefaultSampleCount;

        RHI::IDevice* m_Device = nullptr;
        RHI::ShaderPtr m_VertexShader;
        RHI::ShaderPtr m_GatherShader;
        RHI::ShaderPtr m_ResampleShader;
        RHI::ShaderPtr m_WideCocShader;
        RHI::ShaderPtr m_WideTileMaxShader;
        RHI::ShaderPtr m_WideGatherShader;
        RHI::ShaderPtr m_WideCompositeShader;
        bool m_bWideAvailable = false;
        WideResources m_WideResources;
        RHI::SamplerPtr m_PointSampler;
        RHI::SamplerPtr m_LinearSampler;
        // 同じ形のレイアウトはデバイスで共有し、各パスのセットは別々に借りる。
        RHI::DescriptorSetLayoutPtr m_GatherDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_ResampleDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_WideTileMaxDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_WideGatherDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_WideCompositeDescriptorSetLayout;
        // 持ち主の無い文脈（RenderingCoordinator を通さない検査）で作った使い回さない定数と記述子セット。
        // 提出の完了を知る手段が無いので、パスを手放すまで持つ
        Container::VariableArray<RHI::BufferPtr> m_UnownedBuffers;
        Container::VariableArray<RHI::DescriptorSetPtr> m_UnownedDescriptorSets;

        RHI::TexturePtr m_GatherTexture;
        RHI::RenderPassPtr m_GatherRenderPass;
        RHI::FramebufferPtr m_GatherFramebuffer;
        RHI::PipelinePtr m_GatherPipeline;
        RHI::RenderPassPtr m_ResampleRenderPass;
        RHI::FramebufferPtr m_ResampleFramebuffer;
        RHI::PipelinePtr m_ResamplePipeline;

        RGResourceHandle m_SceneColorHandle;
        RGResourceHandle m_SceneDepthHandle;

        uint32_t m_CurrentWidth = 0u;
        uint32_t m_CurrentHeight = 0u;
        RHI::Format m_CurrentFormat = RHI::Format::UNKNOWN;
        RHI::ITexture* m_FramebufferSceneColorTexture = nullptr;
    };
} // namespace NorvesLib::Core::Rendering
