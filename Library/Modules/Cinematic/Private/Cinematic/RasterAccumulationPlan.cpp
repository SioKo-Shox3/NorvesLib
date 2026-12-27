// シャッター区間の刻みを整数で求め、試料の時刻とジッタを決める。
#include "Cinematic/RasterAccumulationPlan.h"

#include "Rendering/TemporalAA.h"

#include <algorithm>
#include <numeric>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        constexpr uint32_t MaxSampleCount = 256;
        // 固定時計の FixedFrameClock::SetStep で指定できる分母の上限。
        constexpr int64_t MaxStepsPerSecond = 1'000'000'000;
    } // namespace

    bool RasterAccumulationPlan::TryCreate(uint32_t frameRate, uint32_t sampleCount,
                                           int64_t shutterNumerator, int64_t shutterDenominator,
                                           RasterAccumulationPlan& outPlan, Container::String* outError)
    {
        const auto fail = [outError](const TCHAR* reason)
        {
            if (outError)
            {
                *outError = reason;
            }
            return false;
        };

        if (frameRate == 0 || TimelineTicksPerSecond % frameRate != 0)
        {
            return fail(TEXT("フレームレートには 48000 を割り切る正の整数を指定してください。"));
        }
        if (sampleCount == 0 || sampleCount > MaxSampleCount)
        {
            return fail(TEXT("出力フレームごとの試料数 K は 1～256 にしてください。"));
        }
        if (shutterNumerator <= 0 || shutterDenominator <= 0)
        {
            return fail(TEXT("シャッターの秒数を表す分子と分母には、どちらも正の整数を指定してください。"));
        }
        if (shutterNumerator > shutterDenominator / frameRate)
        {
            return fail(TEXT("シャッターの秒数を 1 フレームの長さ（1/fps 秒）以下にしてください。"));
        }

        // シャッターが 1 フレームに占める割合を約分する。直前の検査で分子の積は分母以下と分かる。
        const int64_t numerator = shutterNumerator * frameRate;
        const int64_t divisor = std::gcd(numerator, shutterDenominator);
        const int64_t reducedNumerator = numerator / divisor;
        const int64_t reducedDenominator = shutterDenominator / divisor;
        const int64_t shutterSteps = 2 * sampleCount;
        if (shutterSteps % reducedNumerator != 0)
        {
            return fail(TEXT("1 フレームの刻み数が整数になりません。2 × K を（シャッターの秒数 × fps）で")
                        TEXT("割り切れるように試料数 K、シャッターの秒数、fps のいずれかを変えてください。")
                        TEXT("シャッターを 1/(2 × fps) 秒にすると 4 × K 刻みになります。"));
        }

        // N = (2K ÷ 約分後の分子) × 約分後の分母。N と fps × N の上限を掛け算の前に確かめる。
        const int64_t factor = shutterSteps / reducedNumerator;
        if (reducedDenominator > MaxStepsPerSecond / frameRate / factor)
        {
            return fail(TEXT("1 秒あたりの描画回数が固定時計の上限の 10 億回を超えます。")
                        TEXT("試料数 K を減らすか、シャッターの秒数を長くしてください。"));
        }

        outPlan.m_FrameRate = frameRate;
        outPlan.m_SampleCount = sampleCount;
        outPlan.m_StepsPerFrame = static_cast<uint32_t>(factor * reducedDenominator);
        if (outError)
        {
            outError->clear();
        }
        return true;
    }

    bool RasterAccumulationPlan::TryGetSampleIndex(uint32_t step, uint32_t& outSampleIndex) const
    {
        const uint32_t first = GetFirstSampleStep();
        if (step < first || step > GetLastSampleStep() || (step - first) % 2 != 0)
        {
            return false;
        }
        outSampleIndex = (step - first) / 2;
        return true;
    }

    TimelineTick RasterAccumulationPlan::GetStepTick(int64_t frame, uint32_t step, bool bFreezeShutter) const
    {
        if (frame < -1 || step == 0 || step > m_StepsPerFrame)
        {
            return 0;
        }
        if (bFreezeShutter && step >= GetFirstSampleStep())
        {
            step = m_StepsPerFrame;
        }

        // 通算の刻み番号に 48000 を掛けると長い連番であふれる。フレーム境界は整数 tick なので、
        // ゼロに近い側の境界からの距離だけを丸め、その時刻に足すか引く。
        const TimelineTick ticksPerFrame = TimelineTicksPerSecond / m_FrameRate;
        const TimelineTick steps = m_StepsPerFrame;
        if (frame <= 0)
        {
            const TimelineTick offset = ((steps - step) * ticksPerFrame + steps / 2) / steps;
            return frame * ticksPerFrame - offset;
        }
        const TimelineTick offset = (step * ticksPerFrame + steps / 2) / steps;
        if (frame - 1 > (INT64_MAX - offset) / ticksPerFrame)
        {
            return INT64_MAX;
        }
        return (frame - 1) * ticksPerFrame + offset;
    }

    RasterSampleJitter RasterAccumulationPlan::GetJitter(uint32_t sampleIndex, uint32_t width, uint32_t height) const
    {
        RasterSampleJitter jitter;
        if (sampleIndex >= m_SampleCount)
        {
            return jitter;
        }
        jitter.PixelX = Core::Rendering::TemporalAAHalton(sampleIndex + 1, 2) - 0.5f;
        jitter.PixelY = Core::Rendering::TemporalAAHalton(sampleIndex + 1, 3) - 0.5f;
        jitter.NdcX = width > 0 ? 2.0f * jitter.PixelX / static_cast<float>(width) : 0.0f;
        jitter.NdcY = height > 0 ? 2.0f * jitter.PixelY / static_cast<float>(height) : 0.0f;
        return jitter;
    }

    bool RasterFrameAccumulator::Initialize(uint32_t width, uint32_t height, uint32_t sampleCount)
    {
        const uint64_t pixelCount = static_cast<uint64_t>(width) * height;
        if (pixelCount == 0 || pixelCount > m_Sum.max_size() / 4 || sampleCount == 0 || sampleCount > MaxSampleCount)
        {
            return false;
        }
        m_Sum.resize(static_cast<size_t>(pixelCount) * 4);
        m_Width = width;
        m_Height = height;
        m_SampleCount = sampleCount;
        Reset();
        return true;
    }

    void RasterFrameAccumulator::Reset()
    {
        m_AddedCount = 0;
        std::fill(m_Sum.begin(), m_Sum.end(), 0.0);
    }

    bool RasterFrameAccumulator::AddSample(uint32_t width, uint32_t height, const Container::VariableArray<float>& pixels)
    {
        if (m_Sum.empty() || width != m_Width || height != m_Height || pixels.size() != m_Sum.size())
        {
            return false;
        }
        if (m_AddedCount >= m_SampleCount)
        {
            // 余分な試料が届いたフレームを、枚数がそろったフレームと区別する。
            m_AddedCount = m_SampleCount + 1;
            return false;
        }
        for (size_t i = 0; i < pixels.size(); ++i)
        {
            m_Sum[i] += pixels[i];
        }
        ++m_AddedCount;
        return true;
    }

    bool RasterFrameAccumulator::TryGetAverage(Container::VariableArray<float>& outPixels) const
    {
        if (m_Sum.empty() || m_AddedCount != m_SampleCount)
        {
            return false;
        }
        outPixels.resize(m_Sum.size());
        for (size_t i = 0; i < m_Sum.size(); ++i)
        {
            outPixels[i] = static_cast<float>(m_Sum[i] / m_SampleCount);
        }
        return true;
    }
} // namespace NorvesLib::Modules::Cinematic
