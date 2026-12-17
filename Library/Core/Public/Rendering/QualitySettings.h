#pragma once

// 描画品質のティアごとに設定できる項目をまとめる。既定値は現在の描画設定と同じ High。
// 次の項目は実行中に変更できないため、表に含めない。
// ・AO のサンプル数と霧（Volumetrics）の歩数はシェーダー内の定数。
// ・LOD バイアスは MegaGeometryPass に実行中の変更を受け付ける関数がない。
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

    // 動的解像度で使う描画倍率の範囲。ここでは保持するだけで、描画には適用しない。
    struct QualityRenderScaleRange
    {
        float Min = 1.0f;
        float Max = 1.0f;
    };

    struct QualityDynamicResolution
    {
        bool bEnabled = false;
        float TargetGpuMs = 0.0f; // 0 は目標 GPU 時間が未定。値は人が決める。
        uint32_t Steps = 4u;
    };

    struct QualityShadowSettings
    {
        // 解像度と既定の到達距離は ShadowMapPassSettings の既定値に合わせる。
        uint32_t Resolution = 2048u;
        // シーンが距離を指定しない場合の太陽の影の到達距離（m）。CSM と VSM で共通。
        float MaxDistance = 80.0f;
        // RenderWorld::SetSunShadowMaxDistance などでシーンが指定した距離の上限（m）。
        // VSM の到達距離にも適用する。0 は上限なし。
        float SceneMaxDistanceLimit = 0.0f;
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

    // 資源やパイプラインの作成を伴う重い切り替えかを判定する。
    // 重い切り替えの後は呼び出し側がウォームアップを回す。
    inline bool RequiresQualityResourceRebuild(const QualityTierSettings& previous, const QualityTierSettings& next)
    {
        return previous.Shadow.Resolution != next.Shadow.Resolution ||
               previous.Shadow.PointResolution != next.Shadow.PointResolution ||
               previous.GI.bRTGI != next.GI.bRTGI ||
               previous.GI.bDDGI != next.GI.bDDGI ||
               previous.GI.DDGIProbeScale != next.GI.DDGIProbeScale ||
               previous.Bloom.MipCount != next.Bloom.MipCount ||
               (!previous.AO.bEnabled && next.AO.bEnabled) ||
               (!previous.SSR.bEnabled && next.SSR.bEnabled) ||
               (!previous.DOF.bEnabled && next.DOF.bEnabled) ||
               (!previous.MotionBlur.bEnabled && next.MotionBlur.bEnabled) ||
               (!previous.TAA.bEnabled && next.TAA.bEnabled);
    }

    // SceneView のパスへティアの値を写す。無いパスは飛ばす。
    // GameThread と描画スレッドが止まっている間（起動時の SetupDeferredPipeline の直後、
    // またはフレームの境目）に呼ぶ。
    void ApplyQualityTierToSceneView(SceneView& sceneView, const QualityTierSettings& settings);
} // namespace NorvesLib::Core::Rendering
