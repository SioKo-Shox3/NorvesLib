// 利用者が描画効果の強さや輪郭の表示を調整するための設定を定義する。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /// 輪郭の強調方法。
    enum class AccessibilityOutlineMode : uint8_t
    {
        Off,
        Subtle,
        Strong
    };

    /// 輪郭の表示設定。既定では輪郭を描かない。
    struct AccessibilityOutlineSettings
    {
        /// 輪郭を表示しない（Off、既定）、弱く強調する（Subtle）、強く強調する（Strong）から選ぶ。
        AccessibilityOutlineMode Mode = AccessibilityOutlineMode::Off;
        /// 輪郭の強さに掛ける倍率（0〜1）。既定の 1 では強さを変えない。
        float Strength = 1.0f;
        /// 輪郭の幅（1〜8 ピクセル、既定は 2）。Off のときは使わない。
        float WidthPx = 2.0f;
        /// 隠れた部分にも輪郭を描くかどうか。既定の false では描かない。
        bool bOccludedVisible = false;

        bool operator==(const AccessibilityOutlineSettings&) const = default;
    };

    /// 利用者の描画設定。既定ではシーンの見た目を変えない。
    struct AccessibilityRenderSettings
    {
        /// 動きぼけのシャッター開放時間に掛ける倍率（0〜1）。0 で無効、既定の 1 で元の長さを保つ。
        float MotionBlurScale = 1.0f;
        /// フィルムグレインの強さに掛ける倍率（0〜1）。既定の 1 では強さを変えない。
        float FilmGrainScale = 1.0f;
        /// ブルームの強さに掛ける倍率（0〜1）。既定の 1 では強さを変えない。
        float BloomScale = 1.0f;
        /// ビネットの強さに掛ける倍率（0〜1）。既定の 1 では強さを変えない。
        float VignetteScale = 1.0f;
        /// 閃光を抑える度合い（0〜1）。既定の 0 では自動露出の順応速度を変えない。
        float FlashReduction = 0.0f;
        /// コントラストに掛ける倍率（0.5〜2）。既定の 1 ではコントラストを変えない。
        float ContrastGain = 1.0f;
        /// 輪郭の強調方法と描き方。既定の Off では輪郭を追加しない。
        AccessibilityOutlineSettings Outline;

        bool operator==(const AccessibilityRenderSettings&) const = default;
    };

    /// 閃光の抑えを最大にしたときに自動露出の順応速度を下げる割合。
    inline constexpr float AccessibilityFlashExposureSpeedReduction = 0.8f;

    /// シーンの見た目を変えない既定の設定を返す。
    inline AccessibilityRenderSettings MakeDefaultAccessibilityRenderSettings()
    {
        return AccessibilityRenderSettings{};
    }

    /// 非有限の値は項目ごとの既定値に戻し、有限の値は各範囲に収める。未定義の輪郭モードは Off に戻す。
    inline AccessibilityRenderSettings SanitizeAccessibilityRenderSettings(const AccessibilityRenderSettings& settings)
    {
        const AccessibilityRenderSettings defaults = MakeDefaultAccessibilityRenderSettings();
        const auto sanitize = [](float value, float fallback, float minimum = 0.0f, float maximum = 1.0f)
        {
            return std::isfinite(value) ? std::clamp(value, minimum, maximum) : fallback;
        };

        AccessibilityRenderSettings result = settings;
        result.MotionBlurScale = sanitize(settings.MotionBlurScale, defaults.MotionBlurScale);
        result.FilmGrainScale = sanitize(settings.FilmGrainScale, defaults.FilmGrainScale);
        result.BloomScale = sanitize(settings.BloomScale, defaults.BloomScale);
        result.VignetteScale = sanitize(settings.VignetteScale, defaults.VignetteScale);
        result.FlashReduction = sanitize(settings.FlashReduction, defaults.FlashReduction);
        result.ContrastGain = sanitize(settings.ContrastGain, defaults.ContrastGain, 0.5f, 2.0f);
        result.Outline.Strength = sanitize(settings.Outline.Strength, defaults.Outline.Strength);
        result.Outline.WidthPx = sanitize(settings.Outline.WidthPx, defaults.Outline.WidthPx, 1.0f, 8.0f);
        switch (settings.Outline.Mode)
        {
        case AccessibilityOutlineMode::Off:
        case AccessibilityOutlineMode::Subtle:
        case AccessibilityOutlineMode::Strong:
            break;
        default:
            result.Outline.Mode = AccessibilityOutlineMode::Off;
            break;
        }
        return result;
    }

    /// 自動露出の SpeedBrighten と SpeedDarken に掛ける倍率（0.2〜1）を返す。
    inline float ComputeAccessibilityExposureSpeedScale(const AccessibilityRenderSettings& settings)
    {
        const float flashReduction = SanitizeAccessibilityRenderSettings(settings).FlashReduction;
        return 1.0f - AccessibilityFlashExposureSpeedReduction * flashReduction;
    }
} // namespace NorvesLib::Core::Rendering
