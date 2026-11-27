// ラスタの被写界深度。グラフから借りた画像に描き、結果を後段の SceneColor として渡す。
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

    /** @brief Reference および Wide の割合が無効なときの CoC 半径の上限（入力画像の画素）。 */
    inline constexpr float DepthOfFieldMaxCocRadiusPixels = 16.0f;

    inline constexpr RHI::Format DepthOfFieldOutputFormat = RHI::Format::R16G16B16A16_FLOAT;

    /** @brief Wide の標本数を 24、48、96 のうち最も近い値へ丸める。同距離なら小さい方を使う。 */
    inline uint32_t SnapDepthOfFieldWideSampleCount(uint32_t count)
    {
        if (count <= 36u)
        {
            return 24u;
        }
        return count <= 72u ? 48u : 96u;
    }

    /** @brief 有限な正の割合と画像の高さの積を返す。割合が無効か高さが 0 なら従来の 16 画素を使う。 */
    inline float ComputeDepthOfFieldMaxCocRadiusPixels(const CameraProxy& camera, uint32_t imageHeight)
    {
        const float fraction = camera.Cinematic.Bokeh.MaxCocRadiusFraction;
        if (!std::isfinite(fraction) || fraction <= 0.0f || imageHeight == 0u)
        {
            return DepthOfFieldMaxCocRadiusPixels;
        }
        return fraction * static_cast<float>(imageHeight);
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
     * @brief 入力の色と深度からぼけを描き、入力の色と同じ名前で新しい SceneColor を後段に渡す。
     *
     * Wide はグラフから中間画像を借り、CoC の算出と縮小、タイル最大値、近景と遠景の収集、
     * 全解像度での合成を順に行う。Wide のシェーダーやパイプラインを作れない場合（m_bWideAvailable が false）にだけ、
     * Reference に切り替えて半径 16 画素の円板で全探索する。
     * Wide でそのフレームの定数・記述子セット・フレームバッファを用意できない場合や、中間画像がないか寸法が合わない場合は、
     * 入力の色を CopyTexture でそのまま出力へ写す。転送できない場合は Resample で写す。
     * 中間画像はグラフの一時資源であり、確保に失敗すると他のパスと同じくフレーム全体の記録が止まる。
     * Reference で全探索を描けない場合は Resample で入力の色を写す。それも描けない場合は形式と寸法が一致し、
     * 入出力が転送に対応していれば CopyTexture で写す。ピンホールや検証表示では出力を宣言しない。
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

    private:
        // ハンドルだけを保持し、実際の画像は Execute の間だけ参照する。
        template<typename T>
        struct WideImages
        {
            T HalfColor;
            T HalfCoc;
            T FullCoc;
            T TileMax;
            T NearLayer;
            T FarLayer;
        };

        struct WideStage
        {
            RHI::RenderPassPtr RenderPass;
            RHI::PipelinePtr Pipeline;
        };

        struct FrameDraw;

        DepthOfFieldQuality m_Quality = DepthOfFieldQuality::Wide;
        uint32_t m_WideSampleCount = DepthOfFieldWideDefaultSampleCount;
        RHI::IDevice* m_Device = nullptr;
        RHI::SamplerPtr m_PointSampler;
        RHI::SamplerPtr m_LinearSampler;
        RHI::DescriptorSetLayoutPtr m_GatherDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_ResampleDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_WideGatherDescriptorSetLayout;
        RHI::DescriptorSetLayoutPtr m_WideCompositeDescriptorSetLayout;
        RHI::RenderPassPtr m_OutputRenderPass;
        RHI::PipelinePtr m_ReferencePipeline;
        RHI::PipelinePtr m_ResamplePipeline;
        RHI::PipelinePtr m_CompositePipeline;
        WideStage m_CocStage;
        WideStage m_TileMaxStage;
        WideStage m_GatherWideStage;
        bool m_bWideAvailable = false;
#if NORVES_ENABLE_LOGGING
        bool m_bLoggedInitializationFailure = false;
        bool m_bLoggedTextureCopy = false;
        bool m_bLoggedWideFrameFailure = false;
        bool m_bLoggedOutputFailure = false;
#endif

        // フレームの持ち主がいない文脈で借りた定数とセットは、パスを手放すまで持つ。
        Container::VariableArray<RHI::BufferPtr> m_UnownedBuffers;
        Container::VariableArray<RHI::DescriptorSetPtr> m_UnownedDescriptorSets;

        RGTextureHandle m_SceneColorHandle;
        RGTextureHandle m_SceneDepthHandle;
        RGTextureHandle m_OutputHandle;
        WideImages<RGTextureHandle> m_WideHandles;
        bool m_bWideDeclared = false;
    };
} // namespace NorvesLib::Core::Rendering
