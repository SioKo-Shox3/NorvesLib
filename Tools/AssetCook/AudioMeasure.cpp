#include "AudioMeasure.h"

#include "Container/VariableArray.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::VariableArray;

        bool HasSamples(const AudioSampleView& samples)
        {
            return samples.FrameCount > 0 && samples.Channels[0] &&
                   (samples.ChannelCount == 1 || (samples.ChannelCount == 2 && samples.Channels[1]));
        }

        struct Biquad
        {
            double B0, B1, B2, A1, A2;
            double Z1 = 0;
            double Z2 = 0;

            double Process(double input)
            {
                const double output = B0 * input + Z1;
                Z1 = B1 * input - A1 * output + Z2;
                Z2 = B2 * input - A2 * output;
                return output;
            }
        };

        Biquad MakeHighShelf(double rate)
        {
            const double k = std::tan(std::numbers::pi * 1681.974450955533 / rate);
            constexpr double Q = 0.7071752369554196;
            const double vh = std::pow(10.0, 3.999843853973347 / 20.0);
            const double vb = std::pow(vh, 0.4996667741545416);
            const double a0 = 1 + k / Q + k * k;
            return {(vh + vb * k / Q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / Q + k * k) / a0,
                    2 * (k * k - 1) / a0, (1 - k / Q + k * k) / a0};
        }

        Biquad MakeHighPass(double rate)
        {
            const double k = std::tan(std::numbers::pi * 38.13547087602444 / rate);
            constexpr double Q = 0.5003270373238773;
            const double a0 = 1 + k / Q + k * k;
            // BS.1770 の第 2 段は分子の係数を固定する。
            return {1, -2, 1, 2 * (k * k - 1) / a0, (1 - k / Q + k * k) / a0};
        }

        double MeanAbove(const VariableArray<double>& powers, double threshold)
        {
            double sum = 0;
            size_t count = 0;
            for (double power : powers)
            {
                if (power > threshold)
                {
                    sum += power;
                    ++count;
                }
            }
            return count ? sum / static_cast<double>(count) : 0;
        }

        AudioLoudness IntegratedLoudness(uint32_t channels, uint64_t frames, uint32_t rate, const auto& read)
        {
            if (frames == 0 || (rate != 44100 && rate != 48000))
            {
                return {};
            }

            // 400 ms 未満なら全体を使い、それ以外は末尾の 100 ms 未満を除く。
            const uint64_t step = rate / 10;
            const bool bShort = frames < 4 * step;
            const uint64_t interval = bShort ? frames : step;
            VariableArray<double> powers(static_cast<size_t>(frames / interval), 0.0);
            for (uint32_t channel = 0; channel < channels; ++channel)
            {
                auto shelf = MakeHighShelf(rate);
                auto highPass = MakeHighPass(rate);
                uint64_t frame = 0;
                for (double& power : powers)
                {
                    for (uint64_t i = 0; i < interval; ++i)
                    {
                        const double value = highPass.Process(shelf.Process(read(channel, frame++)));
                        power += value * value;
                    }
                }
            }

            // 先頭から順に、区間の二乗和をブロックの平均二乗に置き換える。
            const size_t width = bShort ? 1 : 4;
            const size_t blocks = powers.size() - width + 1;
            for (size_t i = 0; i < blocks; ++i)
            {
                double sum = 0;
                for (size_t j = 0; j < width; ++j)
                {
                    sum += powers[i + j];
                }
                powers[i] = sum / static_cast<double>(width * interval);
            }
            powers.resize(blocks);

            // 平均二乗で比較すると、相対ゲートの −10 LU は平均の 1/10 に相当する。
            constexpr double Offset = -0.691;
            const double absoluteGate = std::pow(10.0, (-70.0 - Offset) / 10.0);
            const double relativeGate = MeanAbove(powers, absoluteGate) / 10.0;
            const double mean = MeanAbove(powers, std::max(absoluteGate, relativeGate));
            if (mean <= 0)
            {
                return {};
            }
            return {true, Offset + 10.0 * std::log10(mean)};
        }

        constexpr int Taps = 32;
        constexpr int Center = Taps / 2 - 1;

        struct PeakFilter
        {
            double Weights[3][Taps];

            PeakFilter()
            {
                // 位相 0 は元のサンプルを使い、残る 3 相は Kaiser 窓付き sinc で補間する。
                constexpr double Beta = 10.06;
                for (int phase = 1; phase < 4; ++phase)
                {
                    auto& row = Weights[phase - 1];
                    double sum = 0;
                    for (int tap = 0; tap < Taps; ++tap)
                    {
                        const double t = tap - Center - phase / 4.0;
                        const double angle = std::numbers::pi * t;
                        const double u = t / (Taps / 2);
                        const double window = std::cyl_bessel_i(0.0, Beta * std::sqrt(1 - u * u));
                        row[tap] = window * std::sin(angle) / angle;
                        sum += row[tap];
                    }
                    // 窓の定数倍も含め、相ごとに直流利得を 1 にそろえる。
                    for (double& weight : row)
                    {
                        weight /= sum;
                    }
                }
            }
        };

        double SeamRms(uint32_t channels, uint64_t start, uint64_t end, const auto& read)
        {
            const uint64_t k = std::min<uint64_t>(64, end - start);
            double sum = 0;
            for (uint32_t channel = 0; channel < channels; ++channel)
            {
                double previous = read(channel, end - k);
                for (uint64_t i = 1; i < 2 * k; ++i)
                {
                    const uint64_t frame = i < k ? end - k + i : start + (i - k);
                    const double current = read(channel, frame);
                    const double delta = current - previous;
                    sum += delta * delta;
                    previous = current;
                }
            }
            return std::sqrt(sum / static_cast<double>(channels * (2 * k - 1)));
        }
    } // namespace

    AudioLoudness MeasureIntegratedLoudness(const AudioSampleView& samples)
    {
        if (!HasSamples(samples))
        {
            return {};
        }
        return IntegratedLoudness(samples.ChannelCount, samples.FrameCount, samples.SampleRate,
                                  [&](uint32_t channel, uint64_t frame) { return samples.Channels[channel][frame]; });
    }

    double MeasureTruePeak(const AudioSampleView& samples)
    {
        if (!HasSamples(samples))
        {
            return 0;
        }
        static const PeakFilter Filter;
        double peak = 0;
        const auto frames = static_cast<int64_t>(samples.FrameCount);
        for (uint32_t channel = 0; channel < samples.ChannelCount; ++channel)
        {
            const float* input = samples.Channels[channel];
            for (int64_t frame = 0; frame < frames; ++frame)
            {
                peak = std::max(peak, std::abs(static_cast<double>(input[frame])));
                // 波形外のサンプルはゼロなので、範囲内の項だけを足す。
                const int64_t first = frame - Center;
                const int64_t begin = std::max<int64_t>(0, -first);
                const int64_t end = std::min<int64_t>(Taps, frames - first);
                for (const auto& row : Filter.Weights)
                {
                    double value = 0;
                    for (int64_t tap = begin; tap < end; ++tap)
                    {
                        value += row[tap] * input[first + tap];
                    }
                    peak = std::max(peak, std::abs(value));
                }
            }
        }
        return peak;
    }

    AudioMeasurement MeasurePcm16(Core::Container::Span<const uint8_t> pcm, uint16_t channelCount,
                                  uint32_t sampleRate, bool bHasLoop, uint64_t loopStart, uint64_t loopEnd)
    {
        if (!pcm.data() || channelCount < 1 || channelCount > 2 || pcm.size() % (2 * channelCount) != 0)
        {
            return {};
        }
        const uint64_t frames = pcm.size() / (2 * channelCount);
        const auto read = [&](uint32_t channel, uint64_t frame)
        {
            const uint8_t* bytes = pcm.data() + 2 * (frame * channelCount + channel);
            const int value = bytes[0] | (bytes[1] << 8);
            return (value >= 32768 ? value - 65536 : value) / 32768.0;
        };

        AudioMeasurement result;
        if (sampleRate != 0)
        {
            result.DurationSeconds = static_cast<double>(frames) / sampleRate;
        }
        double peak = 0;
        for (uint64_t frame = 0; frame < frames; ++frame)
        {
            for (uint32_t channel = 0; channel < channelCount; ++channel)
            {
                peak = std::max(peak, std::abs(read(channel, frame)));
            }
        }
        if (peak > 0)
        {
            result.bHasPeak = true;
            result.PeakDbfs = 20.0 * std::log10(peak);
            const auto loudness = IntegratedLoudness(channelCount, frames, sampleRate, read);
            result.bHasLoudness = loudness.bMeasured;
            result.IntegratedLufs = loudness.Lufs;
        }
        if (bHasLoop && loopStart < loopEnd && loopEnd <= frames)
        {
            result.bHasSeam = true;
            result.SeamDifferenceRms = SeamRms(channelCount, loopStart, loopEnd, read);
        }
        return result;
    }
} // namespace NorvesLib::Tools::AssetCook
