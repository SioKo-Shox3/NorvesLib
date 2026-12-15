// 環境音の定義を切り替え、各層のゲイン・休眠とリバーブを更新する。
#include "Audio/AmbienceMixerImpl.h"

#include "Audio/AudioClipResource.h"
#include "Audio/SoundSystem.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        constexpr uint64_t kAmbienceOwnerKey = 0x414D4249454E4345ull;
        constexpr float kRemovedLayerFadeSeconds = 0.5f;
        constexpr double kPlayRetrySeconds = 1.0;

        float SmoothingFactor(float seconds, float timeConstant)
        {
            if (timeConstant == 0.0f)
            {
                return 1.0f;
            }
            // exp(x) が 1 に近い場合にも短い更新間隔を反映する。
            return static_cast<float>(-std::expm1(-static_cast<double>(seconds) / timeConstant));
        }
    }

    AmbienceMixerImpl::AmbienceMixerImpl(uint32_t phaseSeed)
        : m_Generator(phaseSeed)
    {
    }

    void AmbienceMixerImpl::SetSoundSystem(SoundSystem* soundSystem)
    {
        if (m_SoundSystem == soundSystem)
        {
            return;
        }
        if (m_SoundSystem)
        {
            m_SoundSystem->StopOwner(kAmbienceOwnerKey, SoundFade{0.0f});
        }
        m_SoundSystem = soundSystem;
        for (auto& layer : m_Layers)
        {
            layer.Play = {};
        }
        m_Diagnostics.ActiveLayerCount = 0;
        m_Diagnostics.DormantLayerCount = static_cast<uint32_t>(m_Layers.size());
    }

    void AmbienceMixerImpl::SetReverbTarget(IAudioMixer* mixer)
    {
        if (m_ReverbTarget != mixer)
        {
            m_ReverbTarget = mixer;
            m_bSentReverb = false;
        }
    }

    void AmbienceMixerImpl::SetListenerPosition(const Math::Vector3& position)
    {
        m_ListenerPosition = position;
    }

    void AmbienceMixerImpl::SetZoneOverride(const AmbienceZoneOverride& zone)
    {
        m_Zone = zone;
        if (zone.bActive)
        {
            m_Zone.Indoor = SanitizeAudioReverbEnvironment({zone.Indoor, 0.0f}).Enclosure;
            m_ZoneTimeConstant = std::isfinite(zone.TimeConstantSeconds) && zone.TimeConstantSeconds >= 0.0f
                                     ? zone.TimeConstantSeconds : kAudioZoneDefaultTimeConstantSeconds;
        }
    }

    void AmbienceMixerImpl::Shutdown()
    {
        SetSoundSystem(nullptr);
        SetReverbTarget(nullptr);
        SetEnvironmentSource(nullptr);
    }

    AmbienceSoundInfo AmbienceMixerImpl::FindSound(SoundId id) const
    {
        const auto* definition = m_SoundSystem->FindDefinition(id);
        if (!definition)
        {
            return {};
        }
        const bool hasStereo = std::any_of(definition->Clips.begin(), definition->Clips.end(), [](const auto& clip) {
            return clip && clip->IsValid() && clip->GetFormat().ChannelCount == 2;
        });
        return {true, definition->bLoop, hasStereo};
    }

    AudioResult AmbienceMixerImpl::Reload(Core::Container::Span<const uint8_t> jsonBytes, AmbienceReloadReport& outReport)
    {
        if (!m_SoundSystem)
        {
            outReport = {};
            outReport.Diagnostics.push_back({AmbienceRejectReason::NoSoundSystem, {}, "環境音の参照を検査するサウンドシステムがありません"});
        }
        else if (ParseAmbienceDefinition(jsonBytes, *this, m_Pending, outReport))
        {
            m_bHasPending = true;
            return AudioResult::Success;
        }

        ++m_Diagnostics.RejectedReloadCount;
        LOG_WARNING_F("AMBIENCE_RELOAD_REJECTED diagnostics=%zu path=%s detail=%s 環境音の定義を拒否しました",
                      outReport.Diagnostics.size(), outReport.Diagnostics.empty() ? "" : outReport.Diagnostics.front().Path.c_str(),
                      outReport.Diagnostics.empty() ? "" : outReport.Diagnostics.front().Detail.c_str());
        return AudioResult::Rejected;
    }

    void AmbienceMixerImpl::ApplyPending()
    {
        Core::Container::VariableArray<Layer> layers(m_Pending.Layers.size());
        Core::Container::VariableArray<Group> groups(m_Pending.Groups.size());
        for (const auto& definition : m_Pending.Layers)
        {
            if (definition.GroupIndex != UINT32_MAX)
            {
                ++groups[definition.GroupIndex].MemberCount;
            }
        }

        for (size_t i = 0; i < layers.size(); ++i)
        {
            const auto& next = m_Pending.Layers[i];
            const auto old = std::find_if(m_Active.Layers.begin(), m_Active.Layers.end(), [&](const auto& entry) {
                return entry.Id == next.Id && entry.Sound == next.Sound && entry.Spatial == next.Spatial;
            });
            if (old != m_Active.Layers.end())
            {
                auto& previous = m_Layers[old - m_Active.Layers.begin()];
                layers[i] = previous;
                // 送り先はボイスの作成時に決まるので、バスが変わる層は鳴らし直す。
                if (old->Bus != next.Bus)
                {
                    layers[i].Play = {};
                }
                else
                {
                    previous.Play.Handle = {};
                }
            }
            if (next.GroupIndex != UINT32_MAX)
            {
                // 名前と構成員が同じグループは、履歴と保持の状態を引き継ぐ。
                auto& group = groups[next.GroupIndex];
                group.bHasHistory = group.bHasHistory && old != m_Active.Layers.end() && old->GroupIndex != UINT32_MAX &&
                                    m_Active.Groups[old->GroupIndex] == m_Pending.Groups[next.GroupIndex] &&
                                    m_Groups[old->GroupIndex].MemberCount == group.MemberCount;
                group.bHolding = group.bHasHistory && m_Groups[old->GroupIndex].bHolding;
            }
        }
        for (const auto& previous : m_Layers)
        {
            if (previous.Play.Handle.IsValid() && m_SoundSystem)
            {
                m_SoundSystem->Stop(previous.Play.Handle, SoundFade{kRemovedLayerFadeSeconds});
            }
        }
        m_Layers = std::move(layers);
        m_Groups = std::move(groups);
        m_Active = std::move(m_Pending);
        m_bHasPending = false;
        m_bHasActive = true;
        ++m_Diagnostics.AppliedReloadCount;
    }

    void AmbienceMixerImpl::SetEnvironmentSource(IAudioEnvironmentSource* source)
    {
        m_Source = source;
    }

    void AmbienceMixerImpl::SetEnvironmentSample(const AudioEnvironmentSample& sample)
    {
        m_Sample = SanitizeAudioEnvironmentSample(sample);
    }

    AudioResult AmbienceMixerImpl::SnapTo(const AudioEnvironmentSample& sample, float fadeSeconds)
    {
        if (!std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
        {
            return AudioResult::InvalidState;
        }
        m_SnapSample = SanitizeAudioEnvironmentSample(sample);
        m_Sample = m_SnapSample;
        m_SnapDuration = fadeSeconds;
        m_bSnapPending = true;
        m_bSnapHold = true;
        m_SnapHoldElapsed = 0.0;
        return AudioResult::Success;
    }

    void AmbienceMixerImpl::UpdateWeights(const AudioEnvironmentSample& sample, float deltaSeconds)
    {
        for (auto& group : m_Groups)
        {
            group.Norm = 0.0;
            group.MaxWeight = 0.0f;
            group.FadeEnergy = 0.0;
        }
        for (size_t i = 0; i < m_Layers.size(); ++i)
        {
            const auto& definition = m_Active.Layers[i];
            auto& layer = m_Layers[i];
            layer.TargetWeight = definition.EvaluateWeight(sample);
            const float blend = m_bSnapHold || layer.SmoothedWeight < 0.0f
                                    ? 1.0f : SmoothingFactor(deltaSeconds, definition.TimeConstantSeconds);
            layer.SmoothedWeight = std::lerp(layer.SmoothedWeight, layer.TargetWeight, blend);
            layer.Pitch = definition.EvaluatePitchSemitones(sample);
            if (definition.GroupIndex != UINT32_MAX)
            {
                auto& group = m_Groups[definition.GroupIndex];
                group.Norm += static_cast<double>(layer.SmoothedWeight) * layer.SmoothedWeight;
                group.MaxWeight = std::max(group.MaxWeight, layer.SmoothedWeight);
            }
        }
        for (auto& group : m_Groups)
        {
            group.Norm = std::sqrt(group.Norm);
        }
    }

    void AmbienceMixerImpl::UpdateGains(float deltaSeconds)
    {
        float progress[kAudioBusCount];
        for (size_t bus = 0; bus < kAudioBusCount; ++bus)
        {
            auto& fade = m_BusFades[bus];
            if (m_bSnapPending)
            {
                fade = {0.0, m_SnapDuration};
            }
            progress[bus] = 1.0f;
            if (fade.Duration > 0.0f)
            {
                fade.Elapsed += deltaSeconds;
                if (fade.Elapsed >= fade.Duration)
                {
                    fade = {};
                }
                else
                {
                    progress[bus] = static_cast<float>(fade.Elapsed / fade.Duration);
                }
            }
        }

        // 各層を処理する前に、保持に入るかをグループごとに一度だけ判定し、正の重みに戻ったら保持を解く。
        // 保持に入る Update だけ、各層の目標を直前のゲイン（履歴がなければ等配分）、始点を直前のゲインに置く。
        // 全層が 0 の間は保持の比を決め直さない。
        for (auto& group : m_Groups)
        {
            const bool bAllZero = !ExceedsAmbienceGroupSilence(group.MaxWeight);
            group.bEnteringHold = bAllZero && !group.bHolding;
            group.bHolding = bAllZero && group.bHolding;
        }
        for (size_t i = 0; i < m_Layers.size(); ++i)
        {
            const auto groupIndex = m_Active.Layers[i].GroupIndex;
            if (groupIndex != UINT32_MAX && m_Groups[groupIndex].bEnteringHold)
            {
                const auto& group = m_Groups[groupIndex];
                auto& layer = m_Layers[i];
                layer.HoldGain = group.bHasHistory ? layer.Gain
                                                   : static_cast<float>(1.0 / std::sqrt(static_cast<double>(group.MemberCount)));
                layer.FadeStartGain = layer.Gain;
            }
        }
        for (auto& group : m_Groups)
        {
            group.bHolding = group.bHolding || group.bEnteringHold;
        }

        for (size_t i = 0; i < m_Layers.size(); ++i)
        {
            const auto& definition = m_Active.Layers[i];
            auto& layer = m_Layers[i];
            if (definition.GroupIndex == UINT32_MAX)
            {
                layer.NormalizedGain = layer.SmoothedWeight;
            }
            else
            {
                const auto& group = m_Groups[definition.GroupIndex];
                // 平滑後の重みの最大が 0 を超えれば、二乗和の平方根を double で使って正規化し、小さい重みどうしの比も保つ。
                // 全層が 0 のときは、保持に入った Update で一度だけ決めた比を目標にする。
                if (ExceedsAmbienceGroupSilence(group.MaxWeight))
                {
                    layer.NormalizedGain = static_cast<float>(layer.SmoothedWeight / group.Norm);
                }
                else
                {
                    layer.NormalizedGain = layer.HoldGain;
                }
            }

            if (m_bSnapPending)
            {
                layer.FadeStartGain = layer.Gain;
            }
            const float busProgress = progress[static_cast<size_t>(definition.Bus)];
            if (definition.GroupIndex == UINT32_MAX)
            {
                const float gain = std::lerp(layer.FadeStartGain, layer.NormalizedGain, busProgress);
                layer.Gain = std::isfinite(gain) ? gain : 0.0f;
                continue;
            }
            const double start = layer.FadeStartGain;
            const double target = layer.NormalizedGain;
            const double energy = std::lerp(start * start, target * target, static_cast<double>(busProgress));
            layer.FadeEnergy = std::isfinite(energy) ? energy : 0.0;
            m_Groups[definition.GroupIndex].FadeEnergy += layer.FadeEnergy;
        }
        for (size_t i = 0; i < m_Layers.size(); ++i)
        {
            const auto groupIndex = m_Active.Layers[i].GroupIndex;
            if (groupIndex != UINT32_MAX)
            {
                auto& layer = m_Layers[i];
                const double total = m_Groups[groupIndex].FadeEnergy;
                const float gain = total > 1e-12 ? static_cast<float>(std::sqrt(layer.FadeEnergy / total)) : layer.NormalizedGain;
                layer.Gain = std::isfinite(gain) ? gain : 0.0f;
            }
        }
        for (auto& group : m_Groups)
        {
            group.bHasHistory = true;
        }
    }

    void AmbienceMixerImpl::UpdatePlayback(const AmbienceLayerDefinition& definition, Layer& layer, float deltaSeconds, uint64_t version, bool bSnapFadeEnds)
    {
        auto& play = layer.Play;
        const bool spatial = definition.Spatial == SoundSpatialMode::ThreeD;
        const auto position = m_ListenerPosition + definition.Offset;
        if (!play.Handle.IsValid() || !m_SoundSystem->IsPlaying(play.Handle))
        {
            play.RetryRemaining -= deltaSeconds;
            if (play.RetryRemaining > 0.0 && version == play.FailedVersion)
            {
                return;
            }
            play = {};
            SoundPlayParams params;
            params.OwnerKey = kAmbienceOwnerKey;
            AudioResult result;
            if (spatial)
            {
                params.Spatialization = AudioSpatialization::World3D;
                result = m_SoundSystem->PlayAtDormant(definition.Sound, position, definition.Bus, params, play.Handle);
            }
            else
            {
                result = m_SoundSystem->PlayGlobalDormant(definition.Sound, definition.Bus, params, play.Handle);
            }
            if (result != AudioResult::Success)
            {
                ++m_Diagnostics.PlayFailedCount;
                play.FailedVersion = version;
                play.RetryRemaining = kPlayRetrySeconds;
                return;
            }
        }

        if (bSnapFadeEnds)
        {
            play.bSendExact = true;
        }

        const float db = layer.Gain > 0.0f ? 20.0f * std::log10(layer.Gain) : -std::numeric_limits<float>::infinity();
        if (play.bDormant && db > kAmbienceDormantExitDb)
        {
            if (play.PendingPhase < 0.0f)
            {
                play.PendingPhase = m_Generator.GetFloat(0.0f, 1.0f);
            }
            // 物理ボイスの解放が遅れて位相を設定できない場合も、その声で再生を続ける。
            m_SoundSystem->SetInstanceResumePhase(play.Handle, play.PendingPhase);
            const auto result = m_SoundSystem->SetInstanceAudible(play.Handle, true);
            if (result == AudioResult::Success || result == AudioResult::AlreadyInState)
            {
                play.bDormant = false;
                play.PendingPhase = -1.0f;
                ++m_Diagnostics.WakeCount;
            }
        }
        else if (!play.bDormant && db < kAmbienceDormantEnterDb)
        {
            const auto result = m_SoundSystem->SetInstanceAudible(play.Handle, false);
            if (result == AudioResult::Success || result == AudioResult::AlreadyInState)
            {
                play.bDormant = true;
                ++m_Diagnostics.SleepCount;
            }
        }

        if (spatial)
        {
            m_SoundSystem->SetEmitterPosition(play.Handle, position);
        }
        if (!play.bDormant)
        {
            // 送ると決めた値は、3D の層でも SoundSystem の空間化の ε で省かず物理ボイスまで届ける。
            // これで送信成功の記録と物理ボイスへの最後の適用値が一致する。
            const bool bVolumeChanged = (play.bSendExact || layer.Gain == play.PreviousGain)
                                            ? layer.Gain != play.LastVolume
                                            : std::abs(layer.Gain - play.LastVolume) >= 1e-4f;
            if (bVolumeChanged && m_SoundSystem->SetVolumeExact(play.Handle, layer.Gain) == AudioResult::Success)
            {
                play.LastVolume = layer.Gain;
            }
            const bool bPitchChanged = (play.bSendExact || layer.Pitch == play.PreviousPitch)
                                           ? layer.Pitch != play.LastPitch
                                           : std::abs(layer.Pitch - play.LastPitch) >= 1e-3f;
            if (bPitchChanged && m_SoundSystem->SetPitchExact(play.Handle, layer.Pitch) == AudioResult::Success)
            {
                play.LastPitch = layer.Pitch;
            }
            if (play.LastVolume == layer.Gain && play.LastPitch == layer.Pitch)
            {
                play.bSendExact = false;
            }
        }
        play.PreviousGain = layer.Gain;
        play.PreviousPitch = layer.Pitch;
    }

    void AmbienceMixerImpl::UpdateReverb(float indoorTarget, float canopy, float blend)
    {
        AudioReverbEnvironment target{indoorTarget, canopy};
        if (m_Zone.bActive && m_Zone.bHasReverbPreset)
        {
            target.Enclosure = m_Zone.ReverbPreset == AudioReverbPresetId::Indoor ? 1.0f : 0.0f;
            target.CanopyDensity = m_Zone.ReverbPreset == AudioReverbPresetId::Forest ? 1.0f : 0.0f;
        }
        m_Reverb = SanitizeAudioReverbEnvironment({std::lerp(m_Reverb.Enclosure, target.Enclosure, blend),
                                                  std::lerp(m_Reverb.CanopyDensity, target.CanopyDensity, blend)});
        if (m_ReverbTarget && (!m_bSentReverb || std::abs(m_Reverb.Enclosure - m_LastSentReverb.Enclosure) >= 1e-5f ||
                               std::abs(m_Reverb.CanopyDensity - m_LastSentReverb.CanopyDensity) >= 1e-5f))
        {
            if (m_ReverbTarget->SetReverbEnvironment(m_Reverb) == AudioResult::Success)
            {
                m_LastSentReverb = m_Reverb;
                m_bSentReverb = true;
            }
        }
    }

    void AmbienceMixerImpl::Update(float deltaSeconds)
    {
        if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
        {
            deltaSeconds = 0.0f;
        }
        if (m_bHasPending)
        {
            ApplyPending();
        }
        // フェードが終わる Update まで、手動の入力や供給元にかかわらず SnapTo の標本を使う。
        auto sample = m_bSnapHold ? m_SnapSample : m_Sample;
        if (!m_bSnapHold && m_Source)
        {
            sample = SanitizeAudioEnvironmentSample(m_Source->SampleEnvironment());
        }
        const float indoorTarget = m_Zone.bActive ? m_Zone.Indoor : sample.Indoor;
        const float blend = !m_bHasEnvironment ? 1.0f : SmoothingFactor(deltaSeconds, m_ZoneTimeConstant);
        m_EffectiveIndoor = std::lerp(m_EffectiveIndoor, indoorTarget, blend);
        sample.Indoor = m_EffectiveIndoor;
        UpdateWeights(sample, deltaSeconds);
        UpdateGains(deltaSeconds);
        const bool bSnapFadeEnds = m_bSnapHold && m_SnapHoldElapsed + deltaSeconds >= m_SnapDuration;
        if (m_SoundSystem)
        {
            const uint64_t version = m_SoundSystem->GetDefinitionVersion();
            for (size_t i = 0; i < m_Layers.size(); ++i)
            {
                UpdatePlayback(m_Active.Layers[i], m_Layers[i], deltaSeconds, version, bSnapFadeEnds);
            }
        }
        UpdateReverb(indoorTarget, sample.CanopyDensity, blend);
        m_bSnapPending = false;
        if (m_bSnapHold)
        {
            m_SnapHoldElapsed += deltaSeconds;
            m_bSnapHold = !bSnapFadeEnds;
        }
        m_bHasEnvironment = true;

        m_Diagnostics.ActiveLayerCount = 0;
        for (auto& layer : m_Layers)
        {
            // 後の層の再生が同時発音数の上限で先の層を止めることがある。
            if (layer.Play.Handle.IsValid() && !m_SoundSystem->IsPlaying(layer.Play.Handle))
            {
                layer.Play = {};
            }
            if (!layer.Play.bDormant)
            {
                ++m_Diagnostics.ActiveLayerCount;
            }
        }
        m_Diagnostics.DormantLayerCount = static_cast<uint32_t>(m_Layers.size()) - m_Diagnostics.ActiveLayerCount;
    }

    bool AmbienceMixerImpl::HasActiveDefinition() const
    {
        return m_bHasActive;
    }

    void AmbienceMixerImpl::GetLayerStates(Core::Container::VariableArray<AmbienceLayerState>& outStates) const
    {
        outStates.clear();
        outStates.reserve(m_Layers.size());
        for (size_t i = 0; i < m_Layers.size(); ++i)
        {
            const auto& definition = m_Active.Layers[i];
            const auto& layer = m_Layers[i];
            const bool playing = layer.Play.Handle.IsValid() && m_SoundSystem->IsPlaying(layer.Play.Handle);
            outStates.push_back({definition.Id, definition.Sound, definition.Bus, layer.TargetWeight, layer.SmoothedWeight,
                                 layer.Gain, layer.Pitch, !playing || layer.Play.bDormant, playing});
        }
    }

    float AmbienceMixerImpl::GetEffectiveIndoor() const
    {
        return m_EffectiveIndoor;
    }

    AudioReverbEnvironment AmbienceMixerImpl::GetReverbEnvironment() const
    {
        return m_Reverb;
    }

    AmbienceRuntimeDiagnostics AmbienceMixerImpl::GetDiagnostics() const
    {
        return m_Diagnostics;
    }
} // 名前空間 NorvesLib::Modules::Audio::Private
