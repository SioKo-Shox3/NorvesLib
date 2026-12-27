// ループ音の定位と距離による休眠・復帰、ダッキング、リバーブを順に確認する。
#include "AudioSmokeScenario.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
#include "Audio/IAudioModule.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"
#include <algorithm>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace
    {
        using namespace NorvesLib::Modules::Audio;
        using NorvesLib::Core::Identity;
        using NorvesLib::Math::Constants;
        using NorvesLib::Math::Vector3;

        constexpr uint64_t kSmokeOwnerKey = 0x415544534D4F4B45ull;
        constexpr double kMoveSeconds = 16.0;

        enum class Stage
        {
            Orbit,
            Distance,
            Duck,
            Reverb
        };

        EAudioSmokeProgress Fail(const char*& outFailure, const char* reason)
        {
            outFailure = reason;
            return EAudioSmokeProgress::Failed;
        }

        Vector3 GetPosition(const AudioListenerState& listener, Stage stage, double seconds)
        {
            if (stage == Stage::Orbit)
            {
                const float azimuth = Constants::TWO_PI * static_cast<float>(seconds / 8.0);
                return listener.Position + (listener.Right * std::sin(azimuth) +
                                            listener.Forward * std::cos(azimuth)) * 5.0f;
            }
            const float distance = stage == Stage::Distance
                ? 25.0f - 2.5f * std::abs(static_cast<float>(seconds) - 8.0f)
                : 3.0f;
            return listener.Position + listener.Forward * distance;
        }

        class AudioSmokeSpatial final : public IAudioSmokeScenario
        {
        public:
            bool Start(IAudioModule&, const NorvesLib::Core::Asset::AssetSystem&, const char*&) override
            {
                m_RainParams.OwnerKey = kSmokeOwnerKey;
                m_RainParams.FadeIn.Seconds = 0.05f;
                m_RainParams.Spatialization = AudioSpatialization::World3D;
                m_RainParams.Spatial.MinDistance = 1.0f;
                m_RainParams.Spatial.MaxDistance = 20.0f;
                return true;
            }

            EAudioSmokeProgress Update(IAudioModule& audio, int64_t nowNs, const char*& outFailure) override
            {
                AudioListenerState listener{};
                auto& sounds = audio.GetSoundSystem();
                if (m_StartNs < 0)
                {
                    if (!m_ListenerWait.Update(audio, nowNs, listener))
                    {
                        return EAudioSmokeProgress::Running;
                    }
                    m_StartNs = nowNs;
                    m_LastPosition = GetPosition(listener, Stage::Orbit, 0.0);
                    if (sounds.PlayAt(Identity("Ambience.RainLoop"), m_LastPosition, m_RainParams, m_Rain)
                        != AudioResult::Success)
                    {
                        return Fail(outFailure, "spatial_play");
                    }
                    LOG_INFO("AUDIO_SMOKE stage=spatial_started listener=%s radius=5.0 period=8.0 laps=2",
                             m_ListenerWait.HasCamera() ? "camera" : "origin");
                    return EAudioSmokeProgress::Running;
                }

                (void)audio.TryGetResolvedListener(listener);
                double seconds = static_cast<double>(nowNs - m_StartNs) / 1'000'000'000.0;
                if (m_Stage == Stage::Orbit || m_Stage == Stage::Distance)
                {
                    // 声の記録は直前の Tick のものなので、時刻も前回位置を指定したときにそろえる。
                    if (m_LastMoveSeconds >= m_NextLogSeconds)
                    {
                        if (LogPosition(sounds, listener))
                        {
                            AdvanceLogTime(m_LastMoveSeconds);
                        }
                        else if (seconds - m_NextLogSeconds >= 1.0)
                        {
                            return Fail(outFailure, "spatial_voice");
                        }
                    }
                    if (m_LastMoveSeconds >= kMoveSeconds && m_NextLogSeconds > kMoveSeconds)
                    {
                        if (!FinishMove(audio, nowNs, outFailure))
                        {
                            return EAudioSmokeProgress::Failed;
                        }
                        seconds = 0.0;
                    }
                }

                if (m_Stage == Stage::Reverb)
                {
                    return UpdateReverb(audio, listener, seconds, outFailure);
                }
                m_LastMoveSeconds = std::min(seconds, kMoveSeconds);
                m_LastPosition = GetPosition(listener, m_Stage, m_LastMoveSeconds);
                if (sounds.SetEmitterPosition(m_Rain, m_LastPosition) != AudioResult::Success)
                {
                    return Fail(outFailure, "spatial_position");
                }
                if (m_Stage == Stage::Duck)
                {
                    return UpdateDuck(audio, listener, nowNs, seconds, outFailure);
                }
                return EAudioSmokeProgress::Running;
            }

            void Stop(IAudioModule& audio) override
            {
                audio.GetSoundSystem().StopOwner(kSmokeOwnerKey, SoundFade{0.0f});
                audio.GetMixer().SetDuckRules({});
                audio.GetMixer().SetReverbEnvironment({});
            }

        private:
            void BeginStage(Stage stage, int64_t nowNs)
            {
                m_Stage = stage;
                m_StartNs = nowNs;
                m_NextLogSeconds = 0.0;
            }

            // 遅いフレームで同じ記録を何度も出さず、次の区切りまで進める。
            void AdvanceLogTime(double seconds, double interval = 0.5)
            {
                m_NextLogSeconds = (std::floor(seconds / interval) + 1.0) * interval;
            }

            bool LogPosition(ISoundSystem& sounds, const AudioListenerState& listener)
            {
                sounds.GetSpatialVoices(m_Voices);
                const Vector3* position = nullptr;
                for (const auto& voice : m_Voices)
                {
                    if (voice.Instance == m_Rain)
                    {
                        position = &voice.EmitterPosition;
                        break;
                    }
                }
                if (!position && (m_Stage == Stage::Orbit || sounds.GetDiagnostics().Voice.VirtualVoiceCount == 0))
                {
                    return false;
                }
                // 休眠中は物理ボイスがないため、直前に指定した位置で計算する。
                const Vector3& emitter = position ? *position : m_LastPosition;
                const auto result = ComputeAudioSpatial(listener, emitter, {}, m_RainParams.Spatial);
                if (m_Stage == Stage::Orbit)
                {
                    const auto offset = emitter - listener.Position;
                    float azimuth = std::atan2(Vector3::Dot(offset, listener.Right),
                                               Vector3::Dot(offset, listener.Forward)) * 180.0f / Constants::PI;
                    // 小数第 1 位への丸めで正面が 360.0 度や負のゼロになるのを防ぐ。
                    azimuth = std::fmod(std::round(azimuth * 10.0f) + 3600.0f, 3600.0f) / 10.0f;
                    LOG_INFO("AUDIO_SMOKE stage=spatial azimuth=%.1f gainL=%.4f gainR=%.4f dist=%.3f",
                             azimuth, result.LeftGain, result.RightGain, result.Distance);
                }
                else
                {
                    LOG_INFO("AUDIO_SMOKE stage=distance dist=%.3f gainL=%.4f gainR=%.4f virtual=%u",
                             result.Distance, result.LeftGain, result.RightGain, position ? 0u : 1u);
                }
                return true;
            }

            bool FinishMove(IAudioModule& audio, int64_t nowNs, const char*& outFailure)
            {
                const auto voice = audio.GetSoundSystem().GetDiagnostics().Voice;
                if (m_Stage == Stage::Orbit)
                {
                    LOG_INFO("AUDIO_SMOKE stage=spatial_done laps=2");
                    m_VirtualizeStart = voice.VirtualizeCount;
                    m_DevirtualizeStart = voice.DevirtualizeCount;
                    BeginStage(Stage::Distance, nowNs);
                    return true;
                }

                const auto sleeps = voice.VirtualizeCount - m_VirtualizeStart;
                const auto wakes = voice.DevirtualizeCount - m_DevirtualizeStart;
                LOG_INFO("AUDIO_SMOKE stage=distance_done virtualize=%llu devirtualize=%llu", sleeps, wakes);
                if (sleeps == 0 || wakes == 0)
                {
                    outFailure = "distance_virtualize";
                    return false;
                }

                AudioDuckRule rule;
                rule.TriggerKind = AudioDuckTriggerKind::DuckTag;
                rule.TriggerTag = Identity("AudioSmoke.Duck");
                rule.Target = AudioBusId::Ambient;
                rule.DuckDb = -12.0f;
                rule.AttackMs = 100;
                rule.HoldMs = 300;
                rule.ReleaseMs = 500;
                if (audio.GetMixer().SetDuckRules({&rule, 1}) != AudioResult::Success)
                {
                    outFailure = "duck_rules";
                    return false;
                }
                BeginStage(Stage::Duck, nowNs);
                return true;
            }

            EAudioSmokeProgress UpdateDuck(IAudioModule& audio, const AudioListenerState& listener,
                                          int64_t nowNs, double seconds, const char*& outFailure)
            {
                auto& sounds = audio.GetSoundSystem();
                auto& mixer = audio.GetMixer();
                while (m_Triggers < 3 && seconds >= 1.0 + 2.0 * m_Triggers)
                {
                    SoundPlayParams params;
                    params.OwnerKey = kSmokeOwnerKey;
                    params.DuckTag = Identity("AudioSmoke.Duck");
                    SoundInstanceHandle impact;
                    if (sounds.PlayGlobal(Identity("Impact.Heavy"), params, impact) != AudioResult::Success)
                    {
                        return Fail(outFailure, "duck_play");
                    }
                    ++m_Triggers;
                }

                const float gain = mixer.GetBusDuckGain(AudioBusId::Ambient);
                m_MinGain = std::min(m_MinGain, gain);
                if (seconds >= m_NextLogSeconds)
                {
                    LOG_INFO("AUDIO_SMOKE stage=duck gain=%.4f", gain);
                    AdvanceLogTime(seconds, 0.25);
                }
                if (seconds < 7.0)
                {
                    return EAudioSmokeProgress::Running;
                }
                LOG_INFO("AUDIO_SMOKE stage=duck_done triggers=3 min_gain=%.4f end_gain=%.4f", m_MinGain, gain);
                if (m_MinGain >= 0.5f || gain < 0.9f)
                {
                    return Fail(outFailure, "duck_gain");
                }
                if (mixer.SetDuckRules({}) != AudioResult::Success)
                {
                    return Fail(outFailure, "duck_rules");
                }
                if (sounds.Stop(m_Rain, SoundFade{0.0f}) != AudioResult::Success)
                {
                    return Fail(outFailure, "spatial_stop");
                }
                BeginStage(Stage::Reverb, nowNs);
                return UpdateReverb(audio, listener, 0.0, outFailure);
            }

            EAudioSmokeProgress UpdateReverb(IAudioModule& audio, const AudioListenerState& listener,
                                            double seconds, const char*& outFailure)
            {
                auto& mixer = audio.GetMixer();
                AudioReverbEnvironment environment;
                environment.Enclosure = static_cast<float>(std::min(seconds / 6.0, 1.0));
                if (mixer.SetReverbEnvironment(environment) != AudioResult::Success)
                {
                    return Fail(outFailure, "reverb_environment");
                }
                if (seconds >= m_NextImpactSeconds && seconds < 8.0)
                {
                    SoundPlayParams params;
                    params.OwnerKey = kSmokeOwnerKey;
                    params.Spatialization = AudioSpatialization::World3D;
                    SoundInstanceHandle impact;
                    const auto position = GetPosition(listener, Stage::Reverb, seconds);
                    if (audio.GetSoundSystem().PlayAt(Identity("Impact.Light"), position, params, impact)
                        != AudioResult::Success)
                    {
                        return Fail(outFailure, "reverb_play");
                    }
                    m_NextImpactSeconds = std::floor(seconds) + 1.0;
                }

                const auto reverb = mixer.GetReverbParameters();
                if (seconds >= m_NextLogSeconds)
                {
                    LOG_INFO("AUDIO_SMOKE stage=reverb enclosure=%.3f decay=%.3f room_hf=%.1f",
                             environment.Enclosure, reverb.DecayTime, reverb.RoomHF);
                    AdvanceLogTime(seconds);
                }
                if (seconds < 8.0)
                {
                    return EAudioSmokeProgress::Running;
                }
                LOG_INFO("AUDIO_SMOKE stage=reverb_done enclosure=1.000 decay=%.3f room_hf=%.1f",
                         reverb.DecayTime, reverb.RoomHF);
                return EAudioSmokeProgress::Finished;
            }

            AudioSmokeListenerWait m_ListenerWait;
            Stage m_Stage = Stage::Orbit;
            int64_t m_StartNs = -1;
            double m_NextLogSeconds = 0.0;
            SoundPlayParams m_RainParams;
            SoundInstanceHandle m_Rain;
            NorvesLib::Core::Container::VariableArray<AudioSpatialVoiceRecord> m_Voices;
            Vector3 m_LastPosition;
            double m_LastMoveSeconds = 0.0;
            uint64_t m_VirtualizeStart = 0;
            uint64_t m_DevirtualizeStart = 0;
            uint32_t m_Triggers = 0;
            float m_MinGain = 1.0f;
            double m_NextImpactSeconds = 0.0;
        };
    }

    AudioSmokeScenarioPtr CreateAudioSmokeSpatial(const AudioSmokeOptions&)
    {
        return NorvesLib::Core::Container::MakeUnique<AudioSmokeSpatial>();
    }
}
#endif
