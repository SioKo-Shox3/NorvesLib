#pragma once

// 描画品質のティアごとに設定できる項目をまとめる。既定値は現在の描画設定と同じ High。
// 次の項目は実行中に変更できないため、表に含めない。
// ・CSM のカスケード数は CSM_CASCADE_COUNT = 4 で固定。

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Text/IdentityPool.h"
#include <cstdint>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    class SceneView;

    enum class QualityTier : uint8_t
    {
        High = 0,
        Medium = 1,
        Low = 2
    };

    inline constexpr uint32_t QualityTierCount = 3u;

    // 範囲外のティアには空文字列を返す。
    inline const char* GetQualityTierName(QualityTier tier)
    {
        static constexpr const char* Names[QualityTierCount] = {"high", "medium", "low"};
        const auto index = static_cast<uint32_t>(tier);
        return index < QualityTierCount ? Names[index] : "";
    }

    // 小文字の名前と完全に一致したときだけ outTier を更新する。
    inline bool TryParseQualityTierName(const char* name, QualityTier& outTier)
    {
        if (name == nullptr)
        {
            return false;
        }

        for (uint32_t index = 0; index < QualityTierCount; ++index)
        {
            const auto tier = static_cast<QualityTier>(index);
            if (std::strcmp(name, GetQualityTierName(tier)) == 0)
            {
                outTier = tier;
                return true;
            }
        }
        return false;
    }

    // 動的解像度で使う段をこの倍率の範囲に絞る。
    struct QualityRenderScaleRange
    {
        float Min = 1.0f;
        float Max = 1.0f;
    };

    // 段ごとに一時資源のプールが増えるため、最大 5 段に制限する。
    inline constexpr uint32_t MaxDynamicResolutionStepCount = 5u;

    struct QualityDynamicResolution
    {
        float TargetGpuMs = 0.0f; // 目標 GPU 時間が正のときだけ動的解像度を使う。
        Container::VariableArray<float> Steps = {1.0f, 0.9f, 0.8f, 0.7f, 0.6f};
    };

    struct QualityShadowSettings
    {
        // 解像度は ShadowMapPassSettings の既定値に合わせる。
        uint32_t Resolution = 2048u;
        // 太陽の影の到達距離の上限（m）。シーンが距離を指定しないときの既定の距離にも、
        // シーンが指定した距離にも掛ける。CSM と VSM で共通。0 は上限なし。
        float MaxDistance = 0.0f;
        uint32_t PointResolution = 512u;
        // 影を落とす点光源の数の上限（0～4）。4 は PointShadowMaxLights と同じ。
        uint32_t MaxPointLights = 4u;
    };

    struct QualityGISettings
    {
        // RTGI と DDGI の使用を許可する。シーン側で無効なら無効のままにする。
        bool bRTGI = true;
        bool bDDGI = true;
        // 対象領域の広さを保ったまま、各軸のプローブ数に掛ける倍率。
        float DDGIProbeScale = 1.0f;
    };

    struct QualityAOSettings
    {
        bool bEnabled = true;
        // GTAO で視線を含む平面（スライス）を何枚調べるか。
        uint32_t Slices = 2u;
        // 各スライスの片側で深度を調べる段数。1 画素あたりの標本数は最大で Slices × 2 × Samples。
        uint32_t Samples = 4u;
    };

    struct QualitySSRSettings
    {
        bool bEnabled = true;
        uint32_t MaxSteps = 64u; // SceneView が設定する SSR の最大歩数。
    };

    struct QualityBloomSettings
    {
        uint32_t MipCount = 6u; // SceneView の既定値。上限は BloomPass::MaxBloomMipCount（8）。
    };

    struct QualityDepthOfFieldSettings
    {
        bool bEnabled = true;
        uint32_t WideSampleCount = 48u; // DepthOfFieldWideDefaultSampleCount と同じ。
    };

    struct QualityMotionBlurSettings
    {
        bool bEnabled = true;
    };

    struct QualityTemporalAASettings
    {
        // TAA の使用を許可する。false ならカメラが TAA を選んでいても FXAA で描く。
        bool bEnabled = true;
    };

    struct QualityVolumetricsSettings
    {
        // 空気遠近を計算するときに視線に沿って進む歩数。
        uint32_t Steps = 32u;
        // 霧だけを計算するときの歩数。局所霧はこの設定にかかわらず 16 歩。
        uint32_t FogOnlySteps = 24u;
    };

    // 気体の計算に使う領域数と圧力の反復倍率。各段の既定値は仮の値。
    struct QualityGasSettings
    {
        uint32_t MaxActiveDomains = 4u; // 0 なら 2 次元の領域をすべて外す。
        float PressureIterationScale = 1.0f; // 2 次元と 3 次元に共通の倍率。
        uint32_t MaxActiveVolumes = 2u; // 0 なら 3 次元の領域をすべて外す。
    };

    struct QualityExtraKnobValue
    {
        Identity Key;
        float Value = 0.0f;
    };

    struct QualityTierSettings
    {
        QualityRenderScaleRange RenderScaleRange;
        QualityDynamicResolution DynamicResolution;
        QualityShadowSettings Shadow;
        QualityGISettings GI;
        QualityAOSettings AO;
        QualitySSRSettings SSR;
        QualityBloomSettings Bloom;
        QualityDepthOfFieldSettings DOF;
        QualityMotionBlurSettings MotionBlur;
        QualityTemporalAASettings TAA;
        QualityVolumetricsSettings Volumetrics;
        QualityGasSettings Gas;
        // MegaGeometryPass が LOD の段を選ぶときの誤差の閾値（画素）。大きいほど粗い段を選ぶ。
        float LodBias = 1.0f;
        // 草の密度や毛のシェル数、雨粒の数など、各機能が QualityManager に登録する値。
        Container::VariableArray<QualityExtraKnobValue> ExtraKnobs;
    };

    // 目標値と最低動作環境。0 と空文字列は未定を表し、値は人が決める。
    struct QualityTierTargets
    {
        float Fps = 0.0f;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        Container::String MinimumSpec;
    };

    struct QualityTierEntry
    {
        Container::String Name;
        QualityTierTargets Targets;
        QualityTierSettings Settings;
    };

    struct QualityTierTable
    {
        QualityTierEntry Tiers[QualityTierCount];
    };

    // 今の描画経路で有効な影・照明・Bloom のパスが、切り替え後に資源を作るかを調べる。
    // 点光源の数は次のティアの上限を掛けた後の値、GI の変化はパケットへ渡す実効値の差を使う。
    // 描画スレッドと GPU の完了を待ち、パスに新しい設定を写す前に呼ぶ。
    bool QualityTierRequiresActivePassResources(const SceneView& sceneView, const QualityTierSettings& next,
                                                uint32_t pointShadowLightCount, bool bGIChanged);

    struct TemporalAATargetExtent
    {
        uint32_t Width = 0u;
        uint32_t Height = 0u;
    };

    // 有効に戻すパスで画像やパイプラインの作成が必要なら true を返す。
    // 主の SceneView に描けるビューポートがあるときだけ呼ぶ。
    // taaTargets には切り替え後に TAA を使う描画先の寸法だけを渡す。空なら TAA の資源は調べない。
    // 動きぼけは内部解像度から各描画先の寸法を求める。内部解像度か形式が不明なら、
    // 直前の SceneColor の寸法と形式を使う。TAA はその場合も形式だけを引き継ぐ。
    // フレームの境目で描画スレッドと GPU の完了を待ち、ApplyQualityTierToSceneView の前に呼ぶ。
    bool QualityTierEnablesUncreatedPasses(const SceneView& sceneView, const QualityTierSettings& previous,
                                           const QualityTierSettings& next,
                                           uint32_t renderWidth, uint32_t renderHeight,
                                           const Container::VariableArray<TemporalAATargetExtent>& taaTargets);

    // SceneView のパスへティアの値を写す。無いパスは飛ばす。
    // GameThread と描画スレッドが止まっている間（起動時の SetupDeferredPipeline の直後、
    // またはフレームの境目）に呼ぶ。
    void ApplyQualityTierToSceneView(SceneView& sceneView, const QualityTierSettings& settings);
} // namespace NorvesLib::Core::Rendering
