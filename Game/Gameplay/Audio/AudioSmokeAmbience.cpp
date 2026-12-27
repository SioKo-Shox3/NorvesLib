// 雨量に応じた環境音の休眠・復帰と、合成した地表での足音の選択を確認する。
#include "AudioSmokeScenario.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
#include "Asset/AssetSystem.h"
#include "Audio/IAudioModule.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace
    {
        using namespace NorvesLib::Modules::Audio;
        using NorvesLib::Core::Asset::AssetKind;
        using NorvesLib::Core::Asset::AssetSystem;
        using NorvesLib::Math::Vector3;

        constexpr const char* kSurfaces[] = {"Grass", "Dirt", "Rock"};

        template <typename Report, typename System>
        bool LoadDefinition(const AssetSystem& assets, System* system, const char* path)
        {
            if (!system)
            {
                LOG_ERROR("音声モジュールに定義の読み込み先がありません path=%s", path);
                return false;
            }
            const auto resolved = assets.ResolveAsset(path, AssetKind::Raw);
            if (!resolved.Succeeded())
            {
                LOG_ERROR("音声の定義を取得できません path=%s status=%u detail=%s",
                          path, static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
                return false;
            }

            Report report;
            const auto result = system->Reload(resolved.Blob.GetSpan(), report);
            if (result == AudioResult::Success)
            {
                return true;
            }
            LOG_ERROR("音声の定義を読み込めません path=%s result=%u", path, static_cast<uint32_t>(result));
            for (const auto& diagnostic : report.Diagnostics)
            {
                LOG_ERROR("音声の定義に問題があります reason=%u field=%s detail=%s",
                          static_cast<uint32_t>(diagnostic.Reason), diagnostic.Path.c_str(), diagnostic.Detail.c_str());
            }
            return false;
        }

        struct SyntheticSurface final : ISurfaceQuery
        {
            SurfaceQueryResult m_Ground;

            SurfaceQueryResult Query(const Vector3&) const override
            {
                return m_Ground;
            }
        };

        class AudioSmokeAmbience final : public IAudioSmokeScenario
        {
        public:
            explicit AudioSmokeAmbience(double rainSeconds)
                : m_RainSeconds(rainSeconds), m_SurfaceSeconds(std::min(3.0, rainSeconds / 6.0))
            {
            }

            bool Start(IAudioModule& audio, const AssetSystem& assets, const char*& outFailure) override
            {
                auto* footsteps = audio.GetFootstepSystem();
                if (!LoadDefinition<FootstepReloadReport>(assets, footsteps, "Audio/Footsteps.json"))
                {
                    outFailure = "footsteps_load";
                    return false;
                }
                auto* ambience = audio.GetAmbienceMixer();
                if (!LoadDefinition<AmbienceReloadReport>(assets, ambience, "Audio/Ambience/Default.ambience.json"))
                {
                    outFailure = "ambience_load";
                    return false;
                }
                m_Footsteps = footsteps;
                m_Ambience = ambience;
                return true;
            }

            EAudioSmokeProgress Update(IAudioModule& audio, int64_t nowNs, const char*& outFailure) override
            {
                AudioListenerState listener{};
                if (m_StartNs < 0)
                {
                    if (m_WaitStartNs < 0)
                    {
                        m_WaitStartNs = nowNs;
                    }
                    if (!m_ListenerWait.Update(audio, nowNs, listener) ||
                        !m_Footsteps->HasActiveDefinition() || !m_Ambience->HasActiveDefinition())
                    {
                        if (nowNs - m_WaitStartNs >= 5'000'000'000)
                        {
                            outFailure = "definition_apply";
                            return EAudioSmokeProgress::Failed;
                        }
                        return EAudioSmokeProgress::Running;
                    }

                    m_StartNs = nowNs;
                    m_Footsteps->SetSurfaceQuery(&m_Surface);
                    m_FootstepStart = m_Footsteps->GetDiagnostics();
                    m_AmbienceStart = m_Ambience->GetDiagnostics();
                    LOG_INFO("AUDIO_SMOKE stage=ambience_started rain_seconds=%.1f layers=%u surfaces=3 surface_source=synthetic",
                             m_RainSeconds, m_AmbienceStart.ActiveLayerCount + m_AmbienceStart.DormantLayerCount);
                }
                else
                {
                    (void)audio.TryGetResolvedListener(listener);
                }

                // 層の状態には直前の Tick で使った雨量とその時刻を添える。
                const auto diagnostics = m_Ambience->GetDiagnostics();
                if (m_LastSeconds >= m_NextLogSeconds)
                {
                    LogLayers(diagnostics);
                    m_NextLogSeconds = (std::floor(m_LastSeconds * 2.0) + 1.0) * 0.5;
                }
                const double seconds = static_cast<double>(nowNs - m_StartNs) / 1'000'000'000.0;
                AudioEnvironmentSample sample{};
                sample.Rain = RainAt(seconds);
                sample.Wetness = sample.Rain;
                m_Ambience->SetEnvironmentSample(sample);

                if (m_LastSeconds < m_RainSeconds)
                {
                    Walk(listener, m_LastSeconds, std::min(seconds, m_RainSeconds));
                    if (seconds >= m_RainSeconds)
                    {
                        FinishFootsteps();
                    }
                }
                m_LastSeconds = seconds;
                if (seconds < m_RainSeconds)
                {
                    return EAudioSmokeProgress::Running;
                }
                if (diagnostics.ActiveLayerCount != 0)
                {
                    if (seconds - m_RainSeconds >= 20.0)
                    {
                        outFailure = "ambience_tail";
                        return EAudioSmokeProgress::Failed;
                    }
                    return EAudioSmokeProgress::Running;
                }

                const auto sleep = diagnostics.SleepCount - m_AmbienceStart.SleepCount;
                const auto wake = diagnostics.WakeCount - m_AmbienceStart.WakeCount;
                const auto failed = diagnostics.PlayFailedCount - m_AmbienceStart.PlayFailedCount;
                LOG_INFO("AUDIO_SMOKE stage=ambience_done sleep=%llu wake=%llu play_failed=%llu", sleep, wake, failed);
                if (!m_bFootstepsResolved)
                {
                    outFailure = "footstep_resolve";
                    return EAudioSmokeProgress::Failed;
                }
                if (sleep == 0 || wake == 0 || failed != 0)
                {
                    outFailure = "ambience_layers";
                    return EAudioSmokeProgress::Failed;
                }
                return EAudioSmokeProgress::Finished;
            }

            void Stop(IAudioModule&) override
            {
                if (!m_Ambience)
                {
                    return;
                }
                if (m_StartNs >= 0)
                {
                    m_Footsteps->SetSurfaceQuery(nullptr);
                }
                m_Footsteps = nullptr;
                m_Ambience->SetEnvironmentSample({});

                // 休眠中の層も声を保持するので、次の Tick で全層を取り除く。
                constexpr uint8_t emptyDefinition[] = R"({"version":1,"layers":[]})";
                AmbienceReloadReport report;
                if (m_Ambience->Reload({emptyDefinition, sizeof(emptyDefinition) - 1}, report) != AudioResult::Success)
                {
                    LOG_ERROR("環境音の層を解除できません detail=%s",
                              report.Diagnostics.empty() ? "" : report.Diagnostics.front().Detail.c_str());
                }
                m_Ambience = nullptr;
            }

        private:
            float RainAt(double seconds) const
            {
                const double ramp = 0.4 * m_RainSeconds;
                return static_cast<float>(std::clamp(std::min(seconds, m_RainSeconds - seconds) / ramp, 0.0, 1.0));
            }

            void LogLayers(const AmbienceRuntimeDiagnostics& diagnostics)
            {
                LOG_INFO("AUDIO_SMOKE stage=ambience elapsed=%.1f rain=%.3f active=%u dormant=%u",
                         m_LastSeconds, RainAt(m_LastSeconds), diagnostics.ActiveLayerCount, diagnostics.DormantLayerCount);
                m_Ambience->GetLayerStates(m_Layers);
                for (const auto& layer : m_Layers)
                {
                    LOG_INFO("AUDIO_SMOKE stage=ambience_layer id=%s gain=%.4f dormant=%u",
                             layer.Id.c_str(), layer.Gain, layer.bDormant ? 1u : 0u);
                }
            }

            void Walk(const AudioListenerState& listener, double begin, double end)
            {
                // 地表の境目で区切り、歩様が変わるときだけ足順と位相を戻す。
                while (begin < end)
                {
                    const double boundary = (m_SurfaceIndex + 1) * m_SurfaceSeconds;
                    const double until = std::min(end, boundary);
                    const float speed = m_GaitId == 0 ? 1.4f : 3.0f;
                    const double duration = until - begin;
                    m_Distance += speed * duration;

                    // 一つの地表を進む間の接地は、最長 3 秒、毎秒 3 歩で最大 9 回。
                    uint8_t feet[9];
                    const auto count = m_Phase.Advance({speed, 0.0f, 0.0f}, static_cast<float>(duration), feet);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        // 区間の終点から各接地までの距離を引き、接地時の位置と雨量を求める。
                        const double back = (count - 1 - i + static_cast<double>(m_Phase.GetPhase())) *
                                            m_Phase.GetSettings().StrideLength;
                        const float offset = static_cast<float>(3.0 - std::abs(std::fmod(m_Distance - back, 12.0) - 6.0));
                        FootfallEvent event{};
                        event.FootIndex = feet[i];
                        event.GaitId = m_GaitId;
                        event.Speed = speed;
                        event.Intensity = m_GaitId == 0 ? 0.5f : 0.9f;
                        event.Position = listener.Position + listener.Forward * 1.5f - listener.Up * 1.6f +
                                         listener.Right * offset;
                        SubmitFootstep(event, RainAt(until - back / speed));
                    }

                    begin = until;
                    if (until == boundary)
                    {
                        ++m_SurfaceIndex;
                        if (m_SurfaceIndex % 3 == 0)
                        {
                            m_GaitId = m_GaitId == 0 ? 1 : 0;
                            const float stride = m_GaitId == 0 ? 0.7f : 1.0f;
                            m_Phase = FootfallPhaseAccumulator({stride, 0.2f, 2});
                        }
                    }
                }
            }

            void SubmitFootstep(const FootfallEvent& event, float rain)
            {
                auto& ground = m_Surface.m_Ground;
                ground.SurfaceName = kSurfaces[m_SurfaceIndex % 3];
                ground.Wetness = rain;
                ground.PuddleDepth = 0.05f * std::clamp((rain - 0.5f) * 2.0f, 0.0f, 1.0f);
                const auto result = m_Footsteps->SubmitFootfall(event);
                const auto diagnostics = m_Footsteps->GetDiagnostics();
                LOG_INFO("AUDIO_SMOKE stage=footstep key=%s resolved=%s foot=%u gait=%u surface=%s wetness=%.2f result=%s",
                         diagnostics.LastRequestedKey.c_str(),
                         diagnostics.LastResolvedKey.empty() ? "none" : diagnostics.LastResolvedKey.c_str(),
                         static_cast<uint32_t>(event.FootIndex), static_cast<uint32_t>(event.GaitId),
                         ground.SurfaceName.c_str(), ground.Wetness,
                         result == AudioResult::Success ? "played" : "failed");
            }

            void FinishFootsteps()
            {
                const auto diagnostics = m_Footsteps->GetDiagnostics();
                const auto submitted = diagnostics.SubmittedCount - m_FootstepStart.SubmittedCount;
                const auto played = diagnostics.PlayedCount - m_FootstepStart.PlayedCount;
                const auto unresolved = diagnostics.UnresolvedCount - m_FootstepStart.UnresolvedCount;
                const auto failed = diagnostics.PlayFailedCount - m_FootstepStart.PlayFailedCount;
                LOG_INFO("AUDIO_SMOKE stage=footsteps_done submitted=%llu played=%llu unresolved=%llu play_failed=%llu",
                         submitted, played, unresolved, failed);
                m_bFootstepsResolved = unresolved == 0 && played != 0;
            }

            const double m_RainSeconds;
            const double m_SurfaceSeconds;
            IFootstepSystem* m_Footsteps = nullptr;
            IAmbienceMixer* m_Ambience = nullptr;
            AudioSmokeListenerWait m_ListenerWait;
            int64_t m_WaitStartNs = -1;
            int64_t m_StartNs = -1;
            double m_LastSeconds = 0.0;
            double m_NextLogSeconds = 0.0;
            FootstepRuntimeDiagnostics m_FootstepStart;
            AmbienceRuntimeDiagnostics m_AmbienceStart;
            NorvesLib::Core::Container::VariableArray<AmbienceLayerState> m_Layers;
            SyntheticSurface m_Surface;
            FootfallPhaseAccumulator m_Phase{{0.7f, 0.2f, 2}};
            uint32_t m_SurfaceIndex = 0;
            uint8_t m_GaitId = 0;
            double m_Distance = 0.0;
            bool m_bFootstepsResolved = false;
        };
    }

    AudioSmokeScenarioPtr CreateAudioSmokeAmbience(const AudioSmokeOptions& options)
    {
        return NorvesLib::Core::Container::MakeUnique<AudioSmokeAmbience>(options.RainSeconds);
    }
}
#endif
