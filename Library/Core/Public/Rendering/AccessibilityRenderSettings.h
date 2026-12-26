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

    /// 色覚の補正方法。赤（Protan）、緑（Deutan）、青（Tritan）のうち、見分けにくい色に合わせて選ぶ。
    enum class AccessibilityColorVisionMode : uint8_t
    {
        None,
        Protan,
        Deutan,
        Tritan
    };

    /// 線形の Rec.709（sRGB と同じ原色）の RGB に掛ける 3×3 の行列。
    struct ColorVisionMatrix
    {
        /// 行が出力、列が入力の RGB 成分に対応する。既定は単位行列。
        float M[3][3] = {
            {1.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 1.0f}
        };

        /// すべての成分が等しいかを返す。
        bool operator==(const ColorVisionMatrix&) const = default;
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
        /// 色覚の補正方法。既定の None では色を変えない。
        AccessibilityColorVisionMode ColorVisionMode = AccessibilityColorVisionMode::None;
        /// 色覚の補正の強さ（0〜1）。0 で無効、既定の 1 で補正をすべて適用する。
        float ColorVisionStrength = 1.0f;

        bool operator==(const AccessibilityRenderSettings&) const = default;
    };

    /// 閃光の抑えを最大にしたときに自動露出の順応速度を下げる割合。
    inline constexpr float AccessibilityFlashExposureSpeedReduction = 0.8f;

    /// シーンの見た目を変えない既定の設定を返す。
    inline AccessibilityRenderSettings MakeDefaultAccessibilityRenderSettings()
    {
        return AccessibilityRenderSettings{};
    }

    /// 非有限の値は項目ごとの既定値に戻し、有限の値は各範囲に収める。未定義の輪郭モードは Off、色覚の補正モードは None に戻す。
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
        result.ColorVisionStrength = sanitize(settings.ColorVisionStrength, defaults.ColorVisionStrength);
        switch (settings.ColorVisionMode)
        {
        case AccessibilityColorVisionMode::None:
        case AccessibilityColorVisionMode::Protan:
        case AccessibilityColorVisionMode::Deutan:
        case AccessibilityColorVisionMode::Tritan:
            break;
        default:
            result.ColorVisionMode = AccessibilityColorVisionMode::None;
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

    /// 入力の RGB をそのまま返す単位行列を作る。
    inline ColorVisionMatrix MakeIdentityColorVisionMatrix()
    {
        return ColorVisionMatrix{};
    }

    /// 色覚を模擬する行列を作る。None または未定義のモードでは単位行列を返す。
    inline ColorVisionMatrix MakeColorVisionSimulationMatrix(AccessibilityColorVisionMode mode)
    {
        /// Machado ら（2009）の重症度 1.0 の模擬行列。各行は出力の赤、緑、青の順に並ぶ。
        static constexpr ColorVisionMatrix protan = {{
            {0.152286f, 1.052583f, -0.204868f},
            {0.114503f, 0.786281f, 0.099216f},
            {-0.003882f, -0.048116f, 1.051998f}
        }};
        /// 同じ表の Deutan（2 型）の係数。
        static constexpr ColorVisionMatrix deutan = {{
            {0.367322f, 0.860646f, -0.227968f},
            {0.280085f, 0.672501f, 0.047413f},
            {-0.011820f, 0.042940f, 0.968881f}
        }};
        /// 同じ表の Tritan（3 型）の係数。
        static constexpr ColorVisionMatrix tritan = {{
            {1.255528f, -0.076749f, -0.178779f},
            {-0.078411f, 0.930809f, 0.147602f},
            {0.004733f, 0.691367f, 0.303900f}
        }};

        ColorVisionMatrix simulation;
        switch (mode)
        {
        case AccessibilityColorVisionMode::Protan:
            simulation = protan;
            break;
        case AccessibilityColorVisionMode::Deutan:
            simulation = deutan;
            break;
        case AccessibilityColorVisionMode::Tritan:
            simulation = tritan;
            break;
        default:
            return MakeIdentityColorVisionMatrix();
        }

        // 表の丸めによるずれを除き、白を白のまま保つために各行の和を 1 にそろえる。
        for (auto& row : simulation.M)
        {
            const float sum = row[0] + row[1] + row[2];
            for (float& value : row)
            {
                value /= sum;
            }
        }
        return simulation;
    }

    /// 模擬行列 S と誤差を振り分ける行列 E から、補正行列 I + s × E × (I − S) を作る。
    /// 強さ s は 0〜1 に収め、NaN は 0 とする。None または強さ 0 では単位行列を返す。
    inline ColorVisionMatrix MakeColorVisionCorrectionMatrix(AccessibilityColorVisionMode mode, float strength)
    {
        const float scale = std::isnan(strength) ? 0.0f : std::clamp(strength, 0.0f, 1.0f);
        if (mode == AccessibilityColorVisionMode::None || scale == 0.0f)
        {
            return MakeIdentityColorVisionMatrix();
        }

        /// Fidaner ら（2005）の daltonize の係数。Protan と Deutan では赤の誤差を緑と青に振り分ける。
        static constexpr float protanDeutanError[3][3] = {
            {0.0f, 0.0f, 0.0f},
            {0.7f, 1.0f, 0.0f},
            {0.7f, 0.0f, 1.0f}
        };
        /// Tritan の係数はこのエンジンで定めた。青の誤差を赤と緑に振り分ける。
        static constexpr float tritanError[3][3] = {
            {1.0f, 0.0f, 0.7f},
            {0.0f, 1.0f, 0.7f},
            {0.0f, 0.0f, 0.0f}
        };

        const auto& redistribution = mode == AccessibilityColorVisionMode::Tritan ? tritanError : protanDeutanError;
        const ColorVisionMatrix identity = MakeIdentityColorVisionMatrix();
        const ColorVisionMatrix simulation = MakeColorVisionSimulationMatrix(mode);
        ColorVisionMatrix result = identity;
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                float correction = 0.0f;
                for (int k = 0; k < 3; ++k)
                {
                    correction += redistribution[row][k] * (identity.M[k][column] - simulation.M[k][column]);
                }
                result.M[row][column] += scale * correction;
            }
        }
        return result;
    }

    /// 設定を有効な範囲に収めた後で、色覚の補正が働くかを返す。
    inline bool IsColorVisionCorrectionActive(const AccessibilityRenderSettings& settings)
    {
        const AccessibilityRenderSettings sanitized = SanitizeAccessibilityRenderSettings(settings);
        return sanitized.ColorVisionMode != AccessibilityColorVisionMode::None && sanitized.ColorVisionStrength > 0.0f;
    }

    /// 設定を有効な範囲に収めて色覚の補正行列を作る。補正が働かないときは単位行列を返す。
    inline ColorVisionMatrix ComputeAccessibilityColorVisionMatrix(const AccessibilityRenderSettings& settings)
    {
        const AccessibilityRenderSettings sanitized = SanitizeAccessibilityRenderSettings(settings);
        return MakeColorVisionCorrectionMatrix(sanitized.ColorVisionMode, sanitized.ColorVisionStrength);
    }
} // namespace NorvesLib::Core::Rendering
