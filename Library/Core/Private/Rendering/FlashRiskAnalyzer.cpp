// 相対輝度と赤の割合の山と谷をたどり、1 秒間に起きた閃光を数える。
#include "Rendering/FlashRiskAnalyzer.h"
#include "Container/VariableArray.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 規則 1〜4 の入力に含まれる NaN は 0 として扱う。
        float ZeroIfNaN(float value)
        {
            return std::isnan(value) ? 0.0f : value;
        }

        // 規則 3 の色度差に使う CIE 1976 の u'、v' を線形 RGB から求める。
        void SetChromaticity(FlashFrameSample& sample, float r, float g, float b)
        {
            const float x = 0.4124564f * r + 0.3575761f * g + 0.1804375f * b;
            const float y = 0.2126729f * r + 0.7151522f * g + 0.0721750f * b;
            const float z = 0.0193339f * r + 0.1191920f * g + 0.9503041f * b;
            const float denominator = x + 15.0f * y + 3.0f * z;
            sample.ChromaticityU = 4.0f * x / denominator;
            sample.ChromaticityV = 9.0f * y / denominator;
        }

        struct Transition
        {
            size_t Start;
            size_t End;
        };

        // 規則 1。隣り合う山と谷の組を、変化が終わったフレームの順に記録する。
        void FindTransitions(Container::Span<const FlashFrameSample> samples, float FlashFrameSample::*field,
                             float threshold, Container::VariableArray<Transition>& out)
        {
            out.clear();
            if (samples.size() < 2)
            {
                return;
            }

            const auto valueAt = [&](size_t i) { return ZeroIfNaN(samples[i].*field); };
            size_t lo = 0;
            size_t hi = 0;
            int dir = 0;
            size_t anchor = 0;
            size_t ext = 0;
            for (size_t i = 1; i < samples.size(); ++i)
            {
                // 同じ値が続くときは最初のフレームを山または谷として残す。
                const float value = valueAt(i);
                if (dir == 0)
                {
                    if (value < valueAt(lo))
                    {
                        lo = i;
                    }
                    if (value > valueAt(hi))
                    {
                        hi = i;
                    }
                    if (valueAt(hi) - valueAt(lo) >= threshold)
                    {
                        dir = hi > lo ? 1 : -1;
                        anchor = hi > lo ? lo : hi;
                        ext = hi > lo ? hi : lo;
                    }
                }
                else if (dir == 1)
                {
                    if (value > valueAt(ext))
                    {
                        ext = i;
                    }
                    else if (valueAt(ext) - value >= threshold)
                    {
                        out.push_back({anchor, ext});
                        anchor = ext;
                        ext = i;
                        dir = -1;
                    }
                }
                else
                {
                    if (value < valueAt(ext))
                    {
                        ext = i;
                    }
                    else if (value - valueAt(ext) >= threshold)
                    {
                        out.push_back({anchor, ext});
                        anchor = ext;
                        ext = i;
                        dir = 1;
                    }
                }
            }

            // 最後の変化は反転せずに終わっても 1 回だけ数える。
            if (dir != 0)
            {
                out.push_back({anchor, ext});
            }
        }

        // 規則 2。輝度差は山と谷を探す段階で判定済み。
        bool IsGeneralTransition(const FlashFrameSample& a, const FlashFrameSample& b, const FlashRiskSettings& settings)
        {
            return std::min(ZeroIfNaN(a.RelativeLuminance), ZeroIfNaN(b.RelativeLuminance)) < settings.MaxDarkerLuminance;
        }

        // 規則 3。飽和した赤を含む変化のうち、色度図上の距離が閾値を超えたものを数える。
        bool IsRedTransition(const FlashFrameSample& a, const FlashFrameSample& b, const FlashRiskSettings& settings)
        {
            const float redRatio = std::max(ZeroIfNaN(a.RedRatio), ZeroIfNaN(b.RedRatio));
            const float du = ZeroIfNaN(a.ChromaticityU) - ZeroIfNaN(b.ChromaticityU);
            const float dv = ZeroIfNaN(a.ChromaticityV) - ZeroIfNaN(b.ChromaticityV);
            return redRatio >= settings.SaturatedRedRatio &&
                   std::sqrt(du * du + dv * dv) > settings.MinRedChromaticityChange;
        }

        // 規則 4。領域が 1 つの視野に収まるとみなし、変化の両端のうち広い側で判定する。
        bool ExceedsAreaThreshold(const FlashFrameSample& a, const FlashFrameSample& b, const FlashRiskSettings& settings)
        {
            const auto fieldArea = [&](const FlashFrameSample& sample)
            {
                return std::min(1.0f, ZeroIfNaN(sample.ScreenArea) / settings.FieldScreenFraction);
            };
            return std::max(fieldArea(a), fieldArea(b)) > settings.MinFlashAreaOfField;
        }

        // 規則 5。区間の両端をそれぞれ前にだけ進め、ちょうど 1 秒前の変化は除く。
        FlashRiskKindReport CountInOneSecond(const Container::VariableArray<Transition>& counted,
                                             const FlashRiskSettings& settings)
        {
            const double fps = std::isfinite(settings.FramesPerSecond) && settings.FramesPerSecond > 0.0f
                                   ? settings.FramesPerSecond : FlashRiskSettings{}.FramesPerSecond;
            const double limit = 2.0 * std::max(0.0f, settings.MaxFlashesPerSecond);
            FlashRiskKindReport report;
            report.TransitionCount = static_cast<uint32_t>(counted.size());
            size_t first = 0;
            for (size_t last = 0; last < counted.size(); ++last)
            {
                while (static_cast<double>(counted[last].End - counted[first].End) >= fps)
                {
                    ++first;
                }
                const uint32_t count = static_cast<uint32_t>(last - first + 1);
                report.MaxTransitionsInOneSecond = std::max(report.MaxTransitionsInOneSecond, count);
                if (count > limit && !report.bViolation)
                {
                    report.FirstViolationFrame = static_cast<int32_t>(counted[last].End);
                    report.bViolation = true;
                }
            }
            report.MaxFlashesPerSecond = 0.5f * static_cast<float>(report.MaxTransitionsInOneSecond);
            return report;
        }
    }

    // 規則 2・3 の輝度と赤の割合を求める前に、sRGB の符号化値を線形の値に戻す。
    float SrgbEncodedToLinear(float encoded)
    {
        return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
    }

    // 規則 2〜4 で使う輝度、赤の割合、色度、面積を 1 フレーム分まとめる。
    FlashFrameSample MakeFlashFrameSample(float linearR, float linearG, float linearB, float screenArea,
                                          const FlashRiskSettings& settings)
    {
        const float r = std::max(0.0f, ZeroIfNaN(linearR));
        const float g = std::max(0.0f, ZeroIfNaN(linearG));
        const float b = std::max(0.0f, ZeroIfNaN(linearB));
        FlashFrameSample sample;
        sample.ScreenArea = ZeroIfNaN(screenArea);
        sample.RelativeLuminance = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        const float sum = r + g + b;
        if (sum < settings.NeutralRgbSum || sum == 0.0f)
        {
            // ほぼ黒なら赤の割合を 0 のままにし、D65 の白の色度を使う。
            SetChromaticity(sample, 1.0f, 1.0f, 1.0f);
        }
        else
        {
            sample.RedRatio = r / sum;
            SetChromaticity(sample, r, g, b);
        }
        return sample;
    }

    // 規則 1〜6。一般と赤の変化をそれぞれ検出し、条件を満たしたものを別々に集計する。
    FlashRiskReport AnalyzeFlashRisk(Container::Span<const FlashFrameSample> samples, const FlashRiskSettings& settings)
    {
        FlashRiskReport report;
        Container::VariableArray<Transition> transitions;
        Container::VariableArray<Transition> counted;

        FindTransitions(samples, &FlashFrameSample::RelativeLuminance, settings.MinLuminanceChange, transitions);
        for (const Transition& change : transitions)
        {
            const auto& a = samples[change.Start];
            const auto& b = samples[change.End];
            if (IsGeneralTransition(a, b, settings) && ExceedsAreaThreshold(a, b, settings))
            {
                counted.push_back(change);
            }
        }
        report.General = CountInOneSecond(counted, settings);

        counted.clear();
        FindTransitions(samples, &FlashFrameSample::RedRatio, settings.RedRatioSwing, transitions);
        for (const Transition& change : transitions)
        {
            const auto& a = samples[change.Start];
            const auto& b = samples[change.End];
            if (IsRedTransition(a, b, settings) && ExceedsAreaThreshold(a, b, settings))
            {
                counted.push_back(change);
            }
        }
        report.Red = CountInOneSecond(counted, settings);
        return report;
    }

    // 規則 6。一般と赤のどちらかが上限を超えれば違反とする。
    bool FlashRiskReport::HasViolation() const
    {
        return General.bViolation || Red.bViolation;
    }
}
