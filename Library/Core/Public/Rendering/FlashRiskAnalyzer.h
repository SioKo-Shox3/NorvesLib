// 開発時に CPU で閃光を検査する。実行時の描画は変えない。
#pragma once

#include "Container/Span.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct FlashRiskSettings
    {
        /// このエンジンの固定時間刻み（撮影時の 1/60 秒）に合わせたフレームレート。
        float FramesPerSecond = 60.0f;
        /// WCAG 2.2 達成基準 2.3.1 で許容する 1 秒あたりの閃光の回数。
        float MaxFlashesPerSecond = 3.0f;
        /// WCAG 2.2 の一般の閃光は、最大相対輝度の 10% 以上の変化を数える。
        float MinLuminanceChange = 0.1f;
        /// WCAG 2.2 の一般の閃光は、暗い側の相対輝度が 0.8 未満のときに数える。
        float MaxDarkerLuminance = 0.8f;
        /// WCAG 2.2 では、線形 RGB の合計に占める赤の割合が 0.8 以上なら飽和した赤とする。
        float SaturatedRedRatio = 0.8f;
        /// WCAG 2.2 の赤の閃光は、色度図上の距離 Δu'v' が 0.2 を超えるときに数える。
        float MinRedChromaticityChange = 0.2f;
        /// WCAG 2.2 では、光る面積が 10 度の視野の 25% を超えるときに数える。
        float MinFlashAreaOfField = 0.25f;
        /// WCAG 2.2 の注にある 10 度の視野の目安（1024×768 の画面のうち 341×256）。
        float FieldScreenFraction = 87296.0f / 786432.0f;
        /// このエンジンでは、赤の割合の変化が 0.1 未満なら雑音として山と谷の検出から除く。
        float RedRatioSwing = 0.1f;
        /// このエンジンでは、線形 RGB の合計が 0.01 未満なら無彩色として扱う。
        float NeutralRgbSum = 0.01f;
    };

    /// 1 フレーム内の検査領域の色と、画面全体に占める面積の割合。
    struct FlashFrameSample
    {
        /// 相対輝度（0〜1）。
        float RelativeLuminance = 0.0f;
        /// 線形 RGB に占める赤の割合 R/(R+G+B)。
        float RedRatio = 0.0f;
        /// CIE 1976 の色度座標 u'。
        float ChromaticityU = 0.0f;
        /// CIE 1976 の色度座標 v'。
        float ChromaticityV = 0.0f;
        /// 検査する領域が画面全体に占める割合（0〜1）。
        float ScreenArea = 1.0f;
    };

    /// 一般または赤の閃光について、変化の数と最初に上限を超えたフレームを記録する。
    struct FlashRiskKindReport
    {
        uint32_t TransitionCount = 0;           // 列全体で条件を満たした変化の数
        uint32_t MaxTransitionsInOneSecond = 0; // 任意の 1 秒間に起きた変化の最大数
        float MaxFlashesPerSecond = 0.0f;       // 変化 2 回で閃光 1 回
        int32_t FirstViolationFrame = -1;       // 先頭を 0 とし、違反がなければ −1
        bool bViolation = false;
    };

    /// 一般と赤の閃光を別々に集計した検査結果。
    struct FlashRiskReport
    {
        FlashRiskKindReport General;
        FlashRiskKindReport Red;
        bool HasViolation() const;
    };

    /// 0〜1 の sRGB 符号化値を線形の値に戻す。
    float SrgbEncodedToLinear(float encoded);

    /// 線形 RGB と画面に占める割合から、1 フレーム分の検査値を作る。
    FlashFrameSample MakeFlashFrameSample(float linearR, float linearG, float linearB, float screenArea,
                                          const FlashRiskSettings& settings);

    /// 同じ領域の検査値を等間隔の時系列で受け取り、一般と赤の閃光を別々に数える。
    FlashRiskReport AnalyzeFlashRisk(Container::Span<const FlashFrameSample> samples, const FlashRiskSettings& settings);
}
