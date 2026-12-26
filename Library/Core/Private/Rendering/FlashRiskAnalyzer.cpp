// 一般と赤の閃光について、条件を初めて満たしたフレームを記録し、1 秒間の変化を数える。
#include "Rendering/FlashRiskAnalyzer.h"
#include "Container/VariableArray.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 入力に含まれる NaN は 0 として扱う。
        float ZeroIfNaN(float value)
        {
            return std::isnan(value) ? 0.0f : value;
        }

        // 赤の色度差に使う CIE 1976 の u'、v' を線形 RGB から求める。
        void SetChromaticity(FlashFrameSample& sample, float r, float g, float b)
        {
            const float x = 0.4124564f * r + 0.3575761f * g + 0.1804375f * b;
            const float y = 0.2126729f * r + 0.7151522f * g + 0.0721750f * b;
            const float z = 0.0193339f * r + 0.1191920f * g + 0.9503041f * b;
            const float denominator = x + 15.0f * y + 3.0f * z;
            sample.ChromaticityU = 4.0f * x / denominator;
            sample.ChromaticityV = 9.0f * y / denominator;
        }

        double EffectiveFramesPerSecond(float fps)
        {
            return std::isfinite(fps) && fps > 0.0f ? fps : FlashRiskSettings{}.FramesPerSecond;
        }

        // 領域が 1 つの視野に収まるとみなし、変化の両端のうち広い側で判定する。
        bool ExceedsAreaThreshold(const FlashFrameSample& a, const FlashFrameSample& b, const FlashRiskSettings& settings)
        {
            const auto fieldArea = [&](const FlashFrameSample& sample)
            {
                return std::min(1.0f, ZeroIfNaN(sample.ScreenArea) / settings.FieldScreenFraction);
            };
            return std::max(fieldArea(a), fieldArea(b)) > settings.MinFlashAreaOfField;
        }

        // 輝度の向きが決まるたびに、全条件を初めて満たした時点を記録する。
        void FindGeneralTransitions(Container::Span<const FlashFrameSample> samples, const FlashRiskSettings& settings,
                                    Container::VariableArray<size_t>& times)
        {
            const double fps = EffectiveFramesPerSecond(settings.FramesPerSecond);
            const auto luminance = [&](size_t i) { return ZeroIfNaN(samples[i].RelativeLuminance); };
            const float threshold = settings.MinLuminanceChange;
            size_t lo = 0;
            size_t hi = 0;
            int dir = 0;
            size_t last = 0;
            size_t anchor = 0;
            size_t ext = 0;
            bool marked = false;
            for (size_t i = 1; i < samples.size(); ++i)
            {
                // 向きを決めたときか変化を数えたときから 1 秒たったら、直前の輝度から追い直す。
                if (dir != 0 && static_cast<double>(i - last) >= fps)
                {
                    dir = 0;
                    lo = hi = i - 1;
                }

                // 同じ値が続くときは最初のフレームを山または谷として残す。
                const float value = luminance(i);
                if (dir == 0)
                {
                    if (value < luminance(lo))
                    {
                        lo = i;
                    }
                    if (value > luminance(hi))
                    {
                        hi = i;
                    }
                    if (luminance(hi) - luminance(lo) >= threshold)
                    {
                        dir = hi > lo ? 1 : -1;
                        anchor = hi > lo ? lo : hi;
                        ext = hi > lo ? hi : lo;
                        marked = false;
                        last = i;
                    }
                }
                else
                {
                    const float advance = dir > 0 ? value - luminance(ext) : luminance(ext) - value;
                    if (advance > 0.0f)
                    {
                        ext = i;
                    }
                    else if (-advance >= threshold)
                    {
                        anchor = ext;
                        ext = i;
                        dir = -dir;
                        marked = false;
                        last = i;
                    }
                }

                if (dir != 0 && !marked && std::abs(value - luminance(anchor)) >= threshold &&
                    std::min(value, luminance(anchor)) < settings.MaxDarkerLuminance &&
                    ExceedsAreaThreshold(samples[anchor], samples[i], settings))
                {
                    times.push_back(i);
                    marked = true;
                    last = i;
                }
            }
        }

        // 直前の変化以降で、今のフレームから 1 秒未満の候補を順にさかのぼる。
        void FindRedTransitions(Container::Span<const FlashFrameSample> samples, const FlashRiskSettings& settings,
                                Container::VariableArray<size_t>& times)
        {
            const double fps = EffectiveFramesPerSecond(settings.FramesPerSecond);
            const auto isRed = [&](size_t i) { return ZeroIfNaN(samples[i].RedRatio) >= settings.SaturatedRedRatio; };
            int state = 0;
            size_t last = 0;
            for (size_t i = 1; i < samples.size(); ++i)
            {
                if (state != 0 && static_cast<double>(i - last) >= fps)
                {
                    state = 0;
                }

                const bool red = isRed(i);
                const int direction = red ? 1 : -1;
                if (direction == state)
                {
                    continue;
                }

                for (size_t gap = 1; gap <= i - last && static_cast<double>(gap) < fps; ++gap)
                {
                    const size_t j = i - gap;
                    if (isRed(j) == red)
                    {
                        continue;
                    }
                    const auto& a = samples[j];
                    const auto& b = samples[i];
                    const float du = ZeroIfNaN(a.ChromaticityU) - ZeroIfNaN(b.ChromaticityU);
                    const float dv = ZeroIfNaN(a.ChromaticityV) - ZeroIfNaN(b.ChromaticityV);
                    if (std::sqrt(du * du + dv * dv) > settings.MinRedChromaticityChange &&
                        ExceedsAreaThreshold(a, b, settings))
                    {
                        times.push_back(i);
                        state = direction;
                        last = i;
                        break;
                    }
                }
            }
        }

        // 区間の両端をそれぞれ前にだけ進め、ちょうど 1 秒前の変化は除く。
        FlashRiskKindReport CountInOneSecond(const Container::VariableArray<size_t>& times,
                                             const FlashRiskSettings& settings)
        {
            const double fps = EffectiveFramesPerSecond(settings.FramesPerSecond);
            const double limit = 2.0 * std::max(0.0f, settings.MaxFlashesPerSecond);
            FlashRiskKindReport report;
            report.TransitionCount = static_cast<uint32_t>(times.size());
            size_t first = 0;
            for (size_t last = 0; last < times.size(); ++last)
            {
                while (static_cast<double>(times[last] - times[first]) >= fps)
                {
                    ++first;
                }
                const uint32_t count = static_cast<uint32_t>(last - first + 1);
                report.MaxTransitionsInOneSecond = std::max(report.MaxTransitionsInOneSecond, count);
                if (count > limit && !report.bViolation)
                {
                    report.FirstViolationFrame = static_cast<int32_t>(times[last]);
                    report.bViolation = true;
                }
            }
            report.MaxFlashesPerSecond = 0.5f * static_cast<float>(report.MaxTransitionsInOneSecond);
            return report;
        }
    }

    // 輝度と赤の割合を求める前に、sRGB の符号化値を線形の値に戻す。
    float SrgbEncodedToLinear(float encoded)
    {
        return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
    }

    // 輝度、赤の割合、色度、面積を 1 フレーム分まとめる。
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
            // 無彩色なら赤の割合を 0 のままにし、D65 の白の色度を使う。
            SetChromaticity(sample, 1.0f, 1.0f, 1.0f);
        }
        else
        {
            sample.RedRatio = r / sum;
            SetChromaticity(sample, r, g, b);
        }
        return sample;
    }

    // 一般と赤の変化の時点を別々に集計する。
    FlashRiskReport AnalyzeFlashRisk(Container::Span<const FlashFrameSample> samples, const FlashRiskSettings& settings)
    {
        FlashRiskReport report;
        Container::VariableArray<size_t> times;
        FindGeneralTransitions(samples, settings, times);
        report.General = CountInOneSecond(times, settings);

        times.clear();
        FindRedTransitions(samples, settings, times);
        report.Red = CountInOneSecond(times, settings);
        return report;
    }

    // 一般と赤のどちらかが上限を超えれば違反とする。
    bool FlashRiskReport::HasViolation() const
    {
        return General.bViolation || Red.bViolation;
    }
}
