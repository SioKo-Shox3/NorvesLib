// 3 本のストリームをループ再生し、ゲームスレッドの停止を挟んで音の途切れと復号時間を記録する。
#include "AudioSmokeScenario.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
#include "Audio/IAudioModule.h"
#include "Container/FixedArray.h"
#include "Debug/FrameTimeline.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace Game::Gameplay::Audio
{
    namespace
    {
        using namespace NorvesLib::Modules::Audio;
        using NorvesLib::Core::Container::FixedArray;
        using NorvesLib::Debug::FrameTimeline;

        constexpr uint64_t kSmokeOwnerKey = 0x415544534D4F4B45ull;
        constexpr double kProgressInterval = 10.0;

        double ToMilliseconds(uint64_t nanoseconds)
        {
            return static_cast<double>(nanoseconds) / 1'000'000.0;
        }

        bool IsLoopingStream(const SoundDefinition* definition)
        {
            if (!definition || !definition->bStream || definition->Clips.empty())
            {
                return false;
            }
            for (const auto& clip : definition->Clips)
            {
                if (!definition->ShouldLoop(clip))
                {
                    return false;
                }
            }
            return true;
        }

        class AudioSmokeStream final : public IAudioSmokeScenario
        {
        public:
            explicit AudioSmokeStream(const AudioSmokeOptions& options)
                : m_Options(options)
            {
            }

            bool Start(IAudioModule& audio, const NorvesLib::Core::Asset::AssetSystem& assets,
                       const char*& outFailure) override
            {
                auto& sounds = audio.GetSoundSystem();
                SoundBankLoadReport report;
                const auto result = sounds.LoadBank(assets, "Audio/Banks/audio_smoke_stream.soundbank.json", report);
                if (result != AudioResult::Success || !report.Diagnostics.empty() ||
                    report.LoadedDefinitionCount != m_Streams.size())
                {
                    LOG_ERROR("ストリーム用バンクの読み込みに失敗しました。result=%u loaded=%u rejected=%u",
                              static_cast<uint32_t>(result), report.LoadedDefinitionCount, report.RejectedDefinitionCount);
                    for (const auto& diagnostic : report.Diagnostics)
                    {
                        LOG_ERROR("ストリーム用バンクの診断 index=%u id=%s reason=%u detail=%s",
                                  diagnostic.DefinitionIndex, diagnostic.DefinitionName.c_str(),
                                  static_cast<uint32_t>(diagnostic.Reason), diagnostic.Detail.c_str());
                    }
                    outFailure = "stream_bank";
                    return false;
                }

                for (const auto& stream : m_Streams)
                {
                    if (!IsLoopingStream(sounds.FindDefinition(stream.Id)))
                    {
                        outFailure = "stream_definition";
                        return false;
                    }
                }
                return true;
            }

            EAudioSmokeProgress Update(IAudioModule& audio, int64_t nowNs, const char*& outFailure) override
            {
                auto& sounds = audio.GetSoundSystem();
                if (m_StartNs < 0)
                {
                    if (!PlayStreams(sounds))
                    {
                        outFailure = "stream_play";
                        return EAudioSmokeProgress::Failed;
                    }
                    m_StartNs = nowNs;
                }
                else
                {
                    // 直前の Tick で 3 本を補充したときの復号時間をまとめて数える。
                    RecordFrame(sounds.GetDiagnostics().Voice);
                }

                for (const auto& stream : m_Streams)
                {
                    if (!sounds.IsPlaying(stream.Handle))
                    {
                        outFailure = "stream_ended";
                        return EAudioSmokeProgress::Failed;
                    }
                }

                const double seconds = static_cast<double>(nowNs - m_StartNs) / 1'000'000'000.0;
                if (seconds >= m_NextLogSeconds)
                {
                    LOG_INFO("AUDIO_SMOKE stage=stream_progress elapsed=%.1f underruns=%llu decode_ms_avg=%.3f decode_ms_max=%.3f",
                             seconds, m_Underruns, AverageDecodeMs(), ToMilliseconds(m_MaxDecodeNs));
                    m_NextLogSeconds = (std::floor(seconds / kProgressInterval) + 1.0) * kProgressInterval;
                }
                if (seconds >= m_Options.Minutes * 60.0)
                {
                    if (m_Options.HitchMs != 0 && m_Hitches == 0)
                    {
                        outFailure = "stream_hitch";
                        return EAudioSmokeProgress::Failed;
                    }
                    LOG_INFO("AUDIO_SMOKE stage=stream_done streams=3 elapsed=%.1f hitches=%u underruns=%llu "
                             "frames=%llu decode_frames=%llu decode_ms_avg=%.3f decode_ms_max=%.3f",
                             seconds, m_Hitches, m_Underruns, m_Frames, m_DecodeFrames,
                             AverageDecodeMs(), ToMilliseconds(m_MaxDecodeNs));
                    return EAudioSmokeProgress::Finished;
                }

                if (m_Options.HitchMs != 0 && m_Hitches == 0 && seconds >= m_Options.HitchAtSeconds)
                {
                    const int64_t start = FrameTimeline::NowTicks();
                    std::this_thread::sleep_for(std::chrono::milliseconds(m_Options.HitchMs));
                    const int64_t ticks = FrameTimeline::NowTicks() - start;
                    const double sleptMs = static_cast<double>(ticks) * 1000.0 / FrameTimeline::TicksPerSecond();
                    ++m_Hitches;
                    LOG_INFO("AUDIO_SMOKE stage=stream_hitch at=%.3f requested_ms=%u slept_ms=%.1f",
                             seconds, m_Options.HitchMs, sleptMs);
                }
                return EAudioSmokeProgress::Running;
            }

            void Stop(IAudioModule& audio) override
            {
                audio.GetSoundSystem().StopOwner(kSmokeOwnerKey, SoundFade{0.0f});
            }

        private:
            bool PlayStreams(ISoundSystem& sounds)
            {
                SoundPlayParams params;
                params.OwnerKey = kSmokeOwnerKey;
                params.FadeIn.Seconds = 0.05f;
                const auto before = sounds.GetDiagnostics().Voice;
                for (auto& stream : m_Streams)
                {
                    if (sounds.PlayGlobal(stream.Id, params, stream.Handle) != AudioResult::Success)
                    {
                        return false;
                    }
                }

                // 初回の充填にかかった時間は、再生中のフレーム集計から外す。
                const auto after = sounds.GetDiagnostics().Voice;
                m_LastDecodeNs = after.StreamDecodeNanoseconds;
                m_UnderrunStart = after.StreamUnderrunCount;
                const double fillMs = ToMilliseconds(after.StreamDecodeNanoseconds - before.StreamDecodeNanoseconds);
                LOG_INFO("AUDIO_SMOKE stage=stream_started streams=3 minutes=%.2f hitch_at=%.1f hitch_ms=%u fill_ms=%.3f",
                         m_Options.Minutes, m_Options.HitchAtSeconds, m_Options.HitchMs, fillMs);
                return true;
            }

            void RecordFrame(const AudioDiagnostics& voice)
            {
                ++m_Frames;
                m_Underruns = voice.StreamUnderrunCount - m_UnderrunStart;
                const uint64_t decodeNs = voice.StreamDecodeNanoseconds - m_LastDecodeNs;
                m_LastDecodeNs = voice.StreamDecodeNanoseconds;
                if (decodeNs != 0)
                {
                    ++m_DecodeFrames;
                    m_TotalDecodeNs += decodeNs;
                    m_MaxDecodeNs = std::max(m_MaxDecodeNs, decodeNs);
                }
            }

            double AverageDecodeMs() const
            {
                return m_DecodeFrames == 0 ? 0.0 : ToMilliseconds(m_TotalDecodeNs) / static_cast<double>(m_DecodeFrames);
            }

            struct Stream
            {
                SoundId Id;
                SoundInstanceHandle Handle;
            };

            AudioSmokeOptions m_Options;
            FixedArray<Stream, 3> m_Streams
            {
                {SoundId("AudioSmoke.Stream1"), {}},
                {SoundId("AudioSmoke.Stream2"), {}},
                {SoundId("AudioSmoke.Stream3"), {}}
            };
            int64_t m_StartNs = -1;
            double m_NextLogSeconds = kProgressInterval;
            uint32_t m_Hitches = 0;
            uint64_t m_UnderrunStart = 0;
            uint64_t m_Underruns = 0;
            uint64_t m_LastDecodeNs = 0;
            uint64_t m_Frames = 0;
            uint64_t m_DecodeFrames = 0;
            uint64_t m_TotalDecodeNs = 0;
            uint64_t m_MaxDecodeNs = 0;
        };
    }

    AudioSmokeScenarioPtr CreateAudioSmokeStream(const AudioSmokeOptions& options)
    {
        return NorvesLib::Core::Container::MakeUnique<AudioSmokeStream>(options);
    }
}
#endif
