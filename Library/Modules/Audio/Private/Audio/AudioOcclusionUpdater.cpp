// 遮蔽の評価結果を平滑化し、背後の高域損失を加えて声ごとに適用する。
#include "Audio/AudioOcclusionUpdater.h"

#include "Audio/IAudioService.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        bool IsFinitePosition(const Math::Vector3& position)
        {
            return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
        }

        float PositiveOrDefault(float value, float fallback)
        {
            return std::isfinite(value) && value > 0.0f ? value : fallback;
        }

        float ComputeRearLossDb(float factor)
        {
            if (!std::isfinite(factor) || factor >= 1.0f)
            {
                return 0.0f;
            }
            return -20.0f * std::log10(std::max(factor, 1.0e-3f));
        }

        float ToCutoff(const Core::Scene::AcousticTransmissionEvaluator* evaluator, float lossDb)
        {
            const float cutoff = evaluator ? evaluator->HighFrequencyLossToCutoffHz(lossDb)
                                           : Core::Scene::ComputeHighFrequencyCutoffHz(Core::Scene::AcousticSettings{}, lossDb);
            return std::clamp(cutoff, kVoiceAcousticMinCutoffHz, kVoiceAcousticMaxCutoffHz);
        }
    }

    size_t AudioOcclusionUpdater::FindVoice(VoiceHandle handle) const
    {
        const auto it = std::find_if(m_Voices.begin(), m_Voices.end(),
                                     [handle](const TrackedVoice& voice) { return voice.Handle == handle; });
        return static_cast<size_t>(it - m_Voices.begin());
    }

    size_t AudioOcclusionUpdater::FindRearVoice(VoiceHandle handle) const
    {
        const auto it = std::find_if(m_RearVoices.begin(), m_RearVoices.end(),
                                     [handle](const RearVoice& voice) { return voice.Handle == handle; });
        return static_cast<size_t>(it - m_RearVoices.begin());
    }

    bool AudioOcclusionUpdater::IsExplicitlyUntracked(VoiceHandle handle) const
    {
        return std::find(m_ExplicitlyUntracked.begin(), m_ExplicitlyUntracked.end(), handle) != m_ExplicitlyUntracked.end();
    }

    AudioResult AudioOcclusionUpdater::TrackVoiceAcoustics(VoiceHandle handle, const Math::Vector3& sourcePosition,
                                                           Core::Scene::ESoundClass soundClass, uint8_t priority)
    {
        if (!handle.IsValid() || !IsFinitePosition(sourcePosition) || soundClass >= Core::Scene::ESoundClass::Count)
        {
            return AudioResult::Rejected;
        }
        const size_t index = FindVoice(handle);
        if (index == m_Voices.size())
        {
            std::erase(m_ExplicitlyUntracked, handle);
            auto& voice = m_Voices.emplace_back();
            voice.Handle = handle;
            voice.RegistrationOrder = m_NextRegistrationOrder++;
            voice.RegisteredSeconds = m_ElapsedSeconds;

            // 評価を待つ間に正面へ戻っても、背後のフィルタを解除できるよう送信履歴を移す。
            const size_t rearIndex = FindRearVoice(handle);
            if (rearIndex != m_RearVoices.size())
            {
                voice.Filter = m_RearVoices[rearIndex].Filter;
                m_RearVoices.erase(m_RearVoices.begin() + rearIndex);
            }
        }
        auto& voice = m_Voices[index];
        voice.Source = sourcePosition;
        voice.SoundClass = soundClass;
        voice.Priority = priority;
        return AudioResult::Success;
    }

    AudioResult AudioOcclusionUpdater::SetVoiceSourcePosition(VoiceHandle handle, const Math::Vector3& sourcePosition)
    {
        const size_t index = FindVoice(handle);
        if (index == m_Voices.size())
        {
            return AudioResult::StaleHandle;
        }
        if (!IsFinitePosition(sourcePosition))
        {
            return AudioResult::Rejected;
        }
        m_Voices[index].Source = sourcePosition;
        return AudioResult::Success;
    }

    AudioResult AudioOcclusionUpdater::UntrackVoice(VoiceHandle handle)
    {
        if (!handle.IsValid())
        {
            return AudioResult::StaleHandle;
        }
        // 背後の処理だけを受けていた声も、次の更新で再び送信対象にしない。
        if (!IsExplicitlyUntracked(handle))
        {
            m_ExplicitlyUntracked.push_back(handle);
        }
        const size_t rearIndex = FindRearVoice(handle);
        if (rearIndex != m_RearVoices.size())
        {
            m_RearVoices.erase(m_RearVoices.begin() + rearIndex);
        }

        const size_t index = FindVoice(handle);
        if (index == m_Voices.size())
        {
            return AudioResult::StaleHandle;
        }
        m_Voices.erase(m_Voices.begin() + index);
        return AudioResult::Success;
    }

    void AudioOcclusionUpdater::SetListenerPosition(const Math::Vector3& position)
    {
        if (IsFinitePosition(position))
        {
            m_ExplicitListener.Position = position;
            m_bExplicitListenerPending = true;
        }
    }

    void AudioOcclusionUpdater::ClearListenerPosition()
    {
        m_bExplicitListenerPending = false;
    }

    void AudioOcclusionUpdater::SetResolvedListenerPosition(const Math::Vector3& position,
                                                             const Core::Scene::PhysicsQueryFilter& filter)
    {
        if (!IsFinitePosition(position))
        {
            ClearResolvedListenerPosition();
            return;
        }
        m_ResolvedListener = {position, filter};
        m_bResolvedListenerSet = true;
    }

    void AudioOcclusionUpdater::ClearResolvedListenerPosition()
    {
        m_ResolvedListener = {};
        m_bResolvedListenerSet = false;
    }

    bool AudioOcclusionUpdater::TryGetVoiceAcoustics(VoiceHandle handle, VoiceAcousticParams& outCurrent) const
    {
        const size_t index = FindVoice(handle);
        if (index == m_Voices.size() || !m_Voices[index].bEvaluated || !m_Voices[index].Filter.bAppliedWithOcclusion)
        {
            return false;
        }
        outCurrent = m_Voices[index].Filter.Current;
        return true;
    }

    AudioOcclusionDiagnostics AudioOcclusionUpdater::GetDiagnostics() const
    {
        auto diagnostics = m_Diagnostics;
        diagnostics.TrackedVoiceCount = static_cast<uint32_t>(m_Voices.size());
        return diagnostics;
    }

    void AudioOcclusionUpdater::SetSettings(const AudioOcclusionSettings& settings)
    {
        const AudioOcclusionSettings defaults;
        m_Settings.VoiceBudgetPerFrame = settings.VoiceBudgetPerFrame > 0 ? settings.VoiceBudgetPerFrame : defaults.VoiceBudgetPerFrame;
        m_Settings.UpdateHz = PositiveOrDefault(settings.UpdateHz, defaults.UpdateHz);
        m_Settings.SmoothingTimeConstantSeconds = PositiveOrDefault(settings.SmoothingTimeConstantSeconds, defaults.SmoothingTimeConstantSeconds);
    }

    void AudioOcclusionUpdater::Reset()
    {
        m_Voices.clear();
        m_Candidates.clear();
        m_SpatialVoices.clear();
        m_RearVoices.clear();
        m_ExplicitlyUntracked.clear();
        ClearListenerPosition();
        ClearResolvedListenerPosition();
        m_ElapsedSeconds = 0.0;
        m_NextRegistrationOrder = 0;
        m_Diagnostics.EvaluatedLastFrame = 0;
    }

    void AudioOcclusionUpdater::Tick(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator,
                                     float deltaSeconds)
    {
        service.GetSpatialVoices(m_SpatialVoices);
        UpdateRearLosses();
        // 停止のフェード中は除外を続ける。
        std::erase_if(m_ExplicitlyUntracked, [&service](VoiceHandle handle)
        {
            AudioVoiceState state;
            return service.GetVoiceState(handle, state) != AudioResult::Success ||
                   state == AudioVoiceState::Drained || state == AudioVoiceState::Destroyed || state == AudioVoiceState::Quarantined;
        });
        const double dt = PositiveOrDefault(deltaSeconds, 0.0f);
        m_ElapsedSeconds += dt;
        m_Diagnostics.EvaluatedLastFrame = 0;
        m_Diagnostics.PrunedVoiceCount += std::erase_if(m_Voices, [&service](const TrackedVoice& voice)
        {
            AudioVoiceState state;
            return service.GetVoiceState(voice.Handle, state) != AudioResult::Success ||
                   (state != AudioVoiceState::Created && state != AudioVoiceState::Submitted && state != AudioVoiceState::Playing);
        });

        if (evaluator && (m_bExplicitListenerPending || m_bResolvedListenerSet))
        {
            // 評価する声が無い更新では、明示位置を次の評価まで保留する。
            if (EvaluateDueVoices(*evaluator, m_bExplicitListenerPending ? m_ExplicitListener : m_ResolvedListener) > 0)
            {
                ClearListenerPosition();
            }
        }
        // 1 − exp(−dt / τ) を、小さな dt でも桁落ちしない形で求める。
        SmoothAndApply(service, evaluator, -std::expm1(-dt / m_Settings.SmoothingTimeConstantSeconds));
    }

    void AudioOcclusionUpdater::UpdateRearLosses()
    {
        for (auto& voice : m_Voices)
        {
            voice.RearLossDb = 0.0f;
        }
        for (auto& voice : m_RearVoices)
        {
            voice.bPresent = false;
        }

        // 送信で追跡が外れる前に、世代を含むハンドルごとに適用先を一つに決める。
        for (const auto& record : m_SpatialVoices)
        {
            if (IsExplicitlyUntracked(record.Voice))
            {
                continue;
            }
            const float lossDb = ComputeRearLossDb(record.RearHighFrequencyFactor);
            const size_t index = FindVoice(record.Voice);
            if (index != m_Voices.size())
            {
                m_Voices[index].RearLossDb = lossDb;
                continue;
            }

            const size_t rearIndex = FindRearVoice(record.Voice);
            if (rearIndex == m_RearVoices.size())
            {
                if (lossDb == 0.0f)
                {
                    continue;
                }
                m_RearVoices.emplace_back().Handle = record.Voice;
            }
            auto& voice = m_RearVoices[rearIndex];
            voice.RearLossDb = lossDb;
            voice.bPresent = true;
        }
    }

    size_t AudioOcclusionUpdater::EvaluateDueVoices(const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                                                    const ListenerInput& listener)
    {
        const auto& settings = evaluator.GetSettings();
        const size_t budget = settings.VoiceBudgetPerFrame > 0 ? settings.VoiceBudgetPerFrame : m_Settings.VoiceBudgetPerFrame;
        const double period = 1.0 / PositiveOrDefault(settings.UpdateHz, m_Settings.UpdateHz);
        m_Candidates.clear();
        for (size_t i = 0; i < m_Voices.size(); ++i)
        {
            const auto& voice = m_Voices[i];
            const double age = voice.bEvaluated ? m_ElapsedSeconds - voice.LastEvaluatedSeconds
                                                : (m_ElapsedSeconds - voice.RegisteredSeconds) + period;
            if (!voice.bEvaluated || age >= period)
            {
                // 待ち時間は伸び続け、優先度の加点は最大 1 周期なので、低い優先度の声にも、
                // 新しい声が入り続けるときの評価済みの声にも順番が回る。
                const double bonus = (voice.Priority / 255.0) * period;
                m_Candidates.push_back({i, age + bonus});
            }
        }
        std::sort(m_Candidates.begin(), m_Candidates.end(), [this](const Candidate& a, const Candidate& b)
        {
            if (a.Score != b.Score)
            {
                return a.Score > b.Score;
            }
            return m_Voices[a.VoiceIndex].RegistrationOrder < m_Voices[b.VoiceIndex].RegistrationOrder;
        });
        const size_t count = std::min(budget, m_Candidates.size());
        for (size_t i = 0; i < count; ++i)
        {
            EvaluateVoice(m_Voices[m_Candidates[i].VoiceIndex], evaluator, listener);
        }
        return count;
    }

    void AudioOcclusionUpdater::EvaluateVoice(TrackedVoice& voice, const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                                              const ListenerInput& listener)
    {
        Core::Scene::AcousticPathQuery query;
        query.Source = voice.Source;
        query.Listener = listener.Position;
        query.Filter = listener.Filter;
        query.SoundClass = voice.SoundClass;
        Core::Scene::AcousticPathResult result;
        if (evaluator.Evaluate(query, result) == Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            // 距離減衰は GR73 の定位が出力係数に掛けるため、ここでは静的幾何・草・地形の遮蔽分だけを当てる。
            // 分類別の遮蔽・マスキングの免除は評価器が利得と高域損失に反映済み。
            const float distanceGainDb = evaluator.GetDistanceGainDb(voice.SoundClass, result.DistanceM);
            voice.TargetGainDb = std::clamp(result.GainDb - distanceGainDb, kVoiceAcousticMinGainDb, 0.0f);
            voice.TargetHighFrequencyLossDb = std::max(0.0f, result.HighFrequencyLossDb);
        }
        else
        {
            ++m_Diagnostics.EvaluationFailureCount;
        }
        voice.LastEvaluatedSeconds = m_ElapsedSeconds;
        voice.bEvaluated = true;
        ++m_Diagnostics.EvaluationCount;
        ++m_Diagnostics.EvaluatedLastFrame;
    }

    void AudioOcclusionUpdater::SmoothAndApply(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator,
                                              double alpha)
    {
        // 送信が不要な場合も声は残す。音量とフィルタの片方だけが成功した場合も、次回は閾値によらず再送する。
        const auto apply = [&](VoiceHandle handle, ApplyState& state, float gainDb, float lossDb, bool bEvaluated)
        {
            if (!bEvaluated && lossDb == 0.0f && !state.bApplied && !state.bRetryApply)
            {
                return true;
            }

            constexpr float gainThresholdDb = 0.01f;
            constexpr double cutoffThresholdLog2 = 0.001;
            const VoiceAcousticParams params{gainDb, ToCutoff(evaluator, lossDb)};
            if (state.bApplied && !state.bRetryApply && (!bEvaluated || state.bAppliedWithOcclusion) &&
                std::abs(params.TargetGainDb - state.Current.TargetGainDb) < gainThresholdDb &&
                std::abs(std::log2(double(params.LowpassCutoffHz) / state.Current.LowpassCutoffHz)) < cutoffThresholdLog2)
            {
                return true;
            }

            const AudioResult result = service.SetVoiceAcoustics(handle, params);
            if (result == AudioResult::StaleHandle || result == AudioResult::InvalidState)
            {
                ++m_Diagnostics.PrunedVoiceCount;
                return false;
            }
            if (result == AudioResult::Success)
            {
                state.Current = params;
                state.bApplied = true;
                state.bAppliedWithOcclusion = bEvaluated;
                state.bRetryApply = false;
                ++m_Diagnostics.AppliedCount;
            }
            else if (result == AudioResult::BackendFailure)
            {
                state.bRetryApply = true;
            }
            return true;
        };

        for (size_t i = m_Voices.size(); i > 0; --i)
        {
            auto& voice = m_Voices[i - 1];
            voice.SmoothedGainDb = static_cast<float>(std::lerp(double(voice.SmoothedGainDb), double(voice.TargetGainDb), alpha));
            voice.SmoothedHighFrequencyLossDb = static_cast<float>(std::lerp(double(voice.SmoothedHighFrequencyLossDb),
                                                                             double(voice.TargetHighFrequencyLossDb), alpha));
            const float lossDb = voice.SmoothedHighFrequencyLossDb + voice.RearLossDb;
            if (!apply(voice.Handle, voice.Filter, voice.SmoothedGainDb, lossDb, voice.bEvaluated))
            {
                voice = m_Voices.back();
                m_Voices.pop_back();
            }
        }
        for (size_t i = m_RearVoices.size(); i > 0; --i)
        {
            auto& voice = m_RearVoices[i - 1];
            if (!voice.bPresent || !apply(voice.Handle, voice.Filter, 0.0f, voice.RearLossDb, false))
            {
                voice = m_RearVoices.back();
                m_RearVoices.pop_back();
            }
        }
    }
}
