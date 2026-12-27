#include "AudioProcessing.h"

#include "AudioMeasure.h"
#include "Resource/AudioImportSettings.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <new>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::AssetImport::AudioImportSettings;
        using Core::AssetImport::AudioNormalizeSettings;
        using Core::Container::AnsiString;

        bool Fail(AnsiString& error, const char* reason)
        {
            error = "audio_processing_failed: ";
            error += reason;
            return false;
        }

        bool ValidateSamples(const ImportedAudio& audio, AnsiString& error)
        {
            if (audio.FrameCount == 0 || audio.SampleRate == 0 || audio.Channels.empty() || audio.Channels.size() > 2)
            {
                return Fail(error, "音声のフレーム数、サンプルレート、チャンネル数のいずれかが不正です。");
            }
            for (const auto& channel : audio.Channels)
            {
                if (channel.size() != audio.FrameCount)
                {
                    return Fail(error, "チャンネルのサンプル数がフレーム数と一致しません。");
                }
                if (std::any_of(channel.begin(), channel.end(), [](float sample) { return !std::isfinite(sample); }))
                {
                    return Fail(error, "音声に NaN または無限大のサンプルが含まれています。");
                }
            }
            return true;
        }

        void Downmix(ImportedAudio& audio)
        {
            auto& left = audio.Channels[0];
            const auto& right = audio.Channels[1];
            for (size_t i = 0; i < left.size(); ++i)
            {
                if (left[i] != right[i])
                {
                    left[i] = static_cast<float>((static_cast<double>(left[i]) + right[i]) / 2.0);
                    audio.bPcm16Exact = false;
                }
            }
            audio.Channels.pop_back();
        }

        void ScaleSample(float& sample, double gain, bool& bPcm16Exact)
        {
            const float scaled = static_cast<float>(sample * gain);
            if (scaled != sample)
            {
                sample = scaled;
                bPcm16Exact = false;
            }
        }

        bool TrimSilence(ImportedAudio& audio, const AudioImportSettings& settings, AudioProcessingReport& report,
                         AnsiString& error)
        {
            if (audio.bHasLoop)
            {
                audio.Warnings.emplace_back("ループがあるため、無音部分をトリムしません。");
                return true;
            }
            if (settings.Loop.Mode == Core::AssetImport::AudioLoopMode::Auto)
            {
                audio.Warnings.emplace_back("ループ位置を自動で探すため、無音部分をトリムしません。");
                return true;
            }

            const auto& trim = settings.Trim;
            const double threshold = std::pow(10.0, trim.ThresholdDb / 20.0);
            const double fadeFrames = std::round(trim.FadeMs * audio.SampleRate / 1000.0);
            const double keepFrames = std::round(trim.MinKeepMs * audio.SampleRate / 1000.0);
            if (!std::isfinite(threshold) || !std::isfinite(fadeFrames) || !std::isfinite(keepFrames) ||
                fadeFrames < 0 || keepFrames < 0)
            {
                return Fail(error, "トリムのしきい値またはフレーム数が不正です。");
            }

            const auto aboveThreshold = [&](uint64_t frame)
            {
                for (const auto& channel : audio.Channels)
                {
                    if (std::abs(static_cast<double>(channel[frame])) > threshold)
                    {
                        return true;
                    }
                }
                return false;
            };
            uint64_t first = 0;
            while (first < audio.FrameCount && !aboveThreshold(first))
            {
                ++first;
            }
            if (first == audio.FrameCount)
            {
                audio.Warnings.emplace_back("しきい値を超えるフレームがないため、無音部分をトリムしません。");
                return true;
            }
            uint64_t end = audio.FrameCount;
            while (end > first + 1 && !aboveThreshold(end - 1))
            {
                --end;
            }

            const double frames = static_cast<double>(audio.FrameCount);
            const auto fade = static_cast<uint64_t>(std::min(fadeFrames, frames));
            const auto minKeep = static_cast<uint64_t>(std::min(keepFrames, frames));
            uint64_t start = first - std::min(first, fade);
            if (end - start < minKeep)
            {
                // 末尾まで延ばしても足りない分だけ、開始位置を前に戻す。
                end = start + std::min(minKeep, audio.FrameCount - start);
                start = end - minKeep;
            }

            const uint64_t length = end - start;
            report.TrimmedFrames = audio.FrameCount - length;
            if (report.TrimmedFrames == 0)
            {
                return true;
            }

            const uint64_t fadeIn = start > 0 ? std::min(fade, first - start) : 0;
            const uint64_t fadeOut = end < audio.FrameCount ? std::min(fade, length / 2) : 0;
            for (auto& channel : audio.Channels)
            {
                if (start > 0)
                {
                    std::memmove(channel.data(), channel.data() + start, length * sizeof(float));
                }
                channel.resize(length);
                // 外側の端点はゼロにし、フェードのすぐ内側で元の振幅に戻す。
                for (uint64_t i = 0; i < fadeIn; ++i)
                {
                    ScaleSample(channel[i], static_cast<double>(i) / static_cast<double>(fadeIn), audio.bPcm16Exact);
                }
                for (uint64_t i = 0; i < fadeOut; ++i)
                {
                    ScaleSample(channel[length - 1 - i], static_cast<double>(i) / static_cast<double>(fadeOut),
                                audio.bPcm16Exact);
                }
            }
            audio.FrameCount = length;
            return true;
        }

        bool Normalize(ImportedAudio& audio, const AudioNormalizeSettings& settings, AudioProcessingReport& report,
                       AnsiString& error)
        {
            AudioSampleView samples;
            samples.ChannelCount = static_cast<uint32_t>(audio.Channels.size());
            samples.FrameCount = audio.FrameCount;
            samples.SampleRate = audio.SampleRate;
            for (uint32_t i = 0; i < samples.ChannelCount; ++i)
            {
                samples.Channels[i] = audio.Channels[i].data();
            }

            const auto loudness = MeasureIntegratedLoudness(samples);
            const double peak = MeasureTruePeak(samples);
            if (!std::isfinite(peak) || peak < 0)
            {
                return Fail(error, "トゥルーピークの測定値が不正です。");
            }
            if (peak == 0)
            {
                audio.Warnings.emplace_back("全サンプルがゼロで統合ラウドネスを測定できないため、音量は変更しません。");
                return true;
            }

            double gainDb = loudness.bMeasured ? settings.TargetLufs - loudness.Lufs : 0.0;
            const double maxGainDb = settings.TruePeakDb - 20.0 * std::log10(peak);
            if (!std::isfinite(gainDb) || !std::isfinite(maxGainDb))
            {
                return Fail(error, "正規化のゲインが有限の値になりません。");
            }
            if (!loudness.bMeasured)
            {
                if (maxGainDb >= 0)
                {
                    audio.Warnings.emplace_back("統合ラウドネスを測定できません。"
                                                "トゥルーピークが上限以下のため、音量は変更しません。");
                    return true;
                }
                gainDb = maxGainDb;
                audio.Warnings.emplace_back("統合ラウドネスを測定できません。"
                                            "トゥルーピークが上限を超えたため、上限まで音量を下げました。");
            }
            else if (gainDb > maxGainDb)
            {
                gainDb = maxGainDb;
                char digits[32];
                const auto result = std::to_chars(digits, digits + sizeof(digits) - 1, loudness.Lufs + gainDb,
                                                  std::chars_format::fixed, 2);
                if (result.ec != std::errc{})
                {
                    return Fail(error, "正規化後のラウドネスの見込み値を文字列に変換できません。");
                }
                *result.ptr = '\0';
                audio.Warnings.emplace_back("トゥルーピークの上限に合わせてゲインを下げました。正規化後の見込みは " +
                                            AnsiString(digits) + " LUFS です。");
            }

            if (gainDb != 0)
            {
                const double gain = std::pow(10.0, gainDb / 20.0);
                for (auto& channel : audio.Channels)
                {
                    for (float& sample : channel)
                    {
                        ScaleSample(sample, gain, audio.bPcm16Exact);
                        if (!std::isfinite(sample))
                        {
                            return Fail(error, "正規化したサンプルが有限の値になりません。");
                        }
                    }
                }
            }
            report.bNormalized = true;
            report.NormalizeGainDb = gainDb;
            return true;
        }
    } // namespace

    bool ProcessImportedAudio(ImportedAudio& audio, const AudioImportSettings& settings,
                              AudioProcessingReport& outReport, AnsiString& outError)
    try
    {
        outReport = {};
        outError.clear();
        const bool bDownmix = settings.Has(Core::AssetImport::AudioKeyMonoDownmix) && settings.bMonoDownmix &&
                              audio.Channels.size() == 2;
        const bool bTrim = settings.Has(Core::AssetImport::AudioKeyTrim);
        const bool bNormalize = settings.Has(Core::AssetImport::AudioKeyNormalize);
        if (!bDownmix && !bTrim && !bNormalize)
        {
            return true;
        }
        if (!ValidateSamples(audio, outError))
        {
            return false;
        }
        if (bDownmix)
        {
            Downmix(audio);
        }
        if (bTrim && !TrimSilence(audio, settings, outReport, outError))
        {
            return false;
        }
        return !bNormalize || Normalize(audio, settings.Normalize, outReport, outError);
    }
    catch (const std::bad_alloc&)
    {
        return Fail(outError, "音声の加工に必要なメモリを確保できません。");
    }
} // namespace NorvesLib::Tools::AssetCook
