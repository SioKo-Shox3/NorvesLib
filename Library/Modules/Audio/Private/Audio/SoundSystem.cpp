#include "Audio/SoundSystem.h"

#include "Audio/AudioClipResource.h"
#include "Audio/AudioClipLoader.h"
#include "Audio/AudioDomain.h"
#include "Audio/AudioMixerDomain.h"
#include "Audio/AudioStreamResource.h"
#include "Asset/AssetSystem.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        constexpr float kSoundVirtualEnterDistanceScale = 1.05f;
        constexpr float kMinimumFadeSeconds = 2.0f / 60.0f;

        AudioBusId GetCategoryBus(SoundCategory category)
        {
            return category == SoundCategory::Ambience ? AudioBusId::Ambient : AudioBusId::Se;
        }

        // バンクの bus、cook 済みクリップのカテゴリの順に送り先を決め、どちらもなければ Se を使う。
        // 定義の category は送り先の判定に使わない。
        AudioBusId ResolveOutputBus(const SoundDefinition& definition, const SoundClip& clip)
        {
            if (definition.bHasBus)
            {
                return definition.Bus;
            }
            using Core::Asset::CookedAudioCategory;
            switch (clip.GetCookedCategory())
            {
            case CookedAudioCategory::Sfx:
            case CookedAudioCategory::Footstep:
                return AudioBusId::Se;
            case CookedAudioCategory::Ambience:
                return AudioBusId::Ambient;
            case CookedAudioCategory::Music:
                return AudioBusId::Music;
            case CookedAudioCategory::Ui:
                return AudioBusId::Ui;
            case CookedAudioCategory::Unspecified:
                break;
            }
            return AudioBusId::Se;
        }

        void ResolveVoiceLoop(const SoundDefinition& definition, const SoundClip& clip, AudioVoiceDesc& desc)
        {
            desc.bLoop = definition.ShouldLoop(clip);
            // ループしないときも定義の範囲を残し、IsPlayableVoiceDesc で矛盾を検出する。
            if (!desc.bLoop || definition.bHasLoopRange)
            {
                desc.LoopBeginFrame = definition.LoopBeginFrame;
                desc.LoopLengthFrames = definition.LoopLengthFrames;
            }
            else if (clip.HasLoop())
            {
                desc.LoopBeginFrame = clip.GetLoopStartFrame();
                desc.LoopLengthFrames = clip.GetLoopEndFrame() - desc.LoopBeginFrame;
            }
            else
            {
                desc.LoopBeginFrame = 0;
                desc.LoopLengthFrames = 0;
            }
        }

        bool IsWorldBus(AudioBusId bus)
        {
            return bus == AudioBusId::Se || bus == AudioBusId::Ambient;
        }

        bool IsValidFade(const SoundFade& fade)
        {
            return std::isfinite(fade.Seconds) &&
                   (fade.Curve == SoundFadeCurve::Linear || fade.Curve == SoundFadeCurve::EqualPower);
        }

        bool IsValidVolume(float volume)
        {
            return std::isfinite(volume) && volume >= 0.0f;
        }

        /** 全成分が有限なら位置・方向・速度として受け付ける。 */
        bool IsFiniteVector(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        /** ピッチとドップラー比から、サービスが使う範囲 [1/1024, ボイス作成時の上限] に丸めた周波数比を返す。 */
        float GetSpatialFrequencyRatio(float semitones, float dopplerRatio, float maxRatio)
        {
            const float ratio = std::exp2(semitones / 12.0f) * dopplerRatio;
            if (!(ratio > kAudioMinVoiceFrequencyRatio))
            {
                return kAudioMinVoiceFrequencyRatio;
            }
            return std::min(ratio, maxRatio);
        }
    }

    SoundSystem::SoundSystem(IAudioService& service, Random::Generator generator, const SoundSystemConfig& config)
        : m_Service(service), m_Generator(std::move(generator)), m_Config(config)
#if NORVES_BUILD_DEBUG
        , m_OwnerThreadId(Thread::Thread::GetCurrentThreadId())
#endif
    {
    }

    void SoundSystem::SetPauseScope(SoundPauseScope scope)
    {
        if (!IsOwnerThread() || m_bShutdown || scope == m_PauseScope)
        {
            return;
        }
        m_PauseScope = scope;
        for (Instance& instance : m_Instances)
        {
            if (instance.bActive && instance.Voice.IsValid() && !instance.bStopVoiceIssued)
            {
                ApplyWorldVoicePause(instance);
            }
        }
    }

    AudioResult SoundSystem::ApplyWorldVoicePause(Instance& instance)
    {
        const bool bPause = m_PauseScope != SoundPauseScope::None && IsWorldBus(instance.VoiceDesc.OutputBus);
        if (bPause == instance.bPausedByScope)
        {
            return AudioResult::Success;
        }
        const AudioResult result = bPause ? m_Service.PauseVoice(instance.Voice) : m_Service.ResumeVoice(instance.Voice);
        if (result == AudioResult::Success)
        {
            instance.bPausedByScope = bPause;
        }
        else if (result == AudioResult::AlreadyInState)
        {
            // ほかの呼び手が先に止めた声の再開は、その呼び手に任せる。
            instance.bPausedByScope = false;
        }
        else
        {
            LOG_WARNING("AUDIO_PAUSE world_paused=%d voice=%u result=%d 世界の音の一時停止状態を変更できませんでした。",
                        bPause, instance.Voice.Index, static_cast<int>(result));
            return result;
        }
        return AudioResult::Success;
    }

    void SoundSystem::BindMixer(AudioMixerDomain* mixer)
    {
        m_Mixer = mixer;
    }

    bool SoundSystem::IsOwnerThread() const
    {
#if NORVES_BUILD_DEBUG
        if (m_OwnerThreadId != Thread::Thread::GetCurrentThreadId())
        {
            LOG_ERROR("SoundSystem は構築したスレッドからのみ呼び出せます。");
            return false;
        }
#endif
        return true;
    }

    AudioResult SoundSystem::LoadBank(const Core::Asset::AssetSystem& assets,
                                      Core::Container::AnsiStringView bankLogicalPath, SoundBankLoadReport& outReport)
    {
        outReport = {};
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        if (m_Mixer)
        {
            // ゲーム側で個別に設定を読む必要がないよう、最初のバンクと同じアセットから Audio/Mixer.json を読む。
            m_Mixer->EnsureDefaultConfigLoaded(assets);
        }
        if (m_Banks.find(Core::Identity(bankLogicalPath)) != m_Banks.end())
        {
            return AudioResult::AlreadyInState;
        }
        const auto resolved = assets.ResolveAsset(bankLogicalPath, Core::Asset::AssetKind::Raw);
        if (!resolved.Succeeded())
        {
            SoundBankDiagnostic diagnostic;
            diagnostic.Reason = SoundBankRejectReason::BankNotFound;
            diagnostic.Detail = Core::Container::String(bankLogicalPath);
            outReport.Diagnostics.push_back(std::move(diagnostic));
            return AudioResult::InvalidState;
        }
        const SoundBankClipResolver resolveClip([&assets](const Core::Container::String& path, SoundClip& outClip)
        {
            return LoadAudioClip(assets, Core::Container::AnsiStringView(path.data(), path.size()), outClip);
        });
        // raw のエントリは入力そのもので、パッケージの見出しは解決時に除かれている。
        return LoadBankFromText(bankLogicalPath, resolved.Blob.GetSpan(), resolveClip, outReport);
    }

    AudioResult SoundSystem::LoadBankFromText(Core::Container::AnsiStringView bankKey,
                                              Core::Container::Span<const uint8_t> jsonBytes,
                                              const SoundBankClipResolver& resolveClip, SoundBankLoadReport& outReport)
    {
        outReport = {};
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        const Core::Identity key(bankKey);
        if (m_Banks.find(key) != m_Banks.end())
        {
            return AudioResult::AlreadyInState;
        }
        auto parsed = ParseSoundBank(jsonBytes, resolveClip);
        outReport = std::move(parsed.Report);
        if (!parsed.bBankAccepted || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }

        Core::Container::VariableArray<SoundId> registeredIds;
        const size_t parseDiagnosticCount = outReport.Diagnostics.size();
        size_t rejectedIndex = 0;
        uint32_t definitionIndex = 0;
        for (SoundDefinition& definition : parsed.Definitions)
        {
            // パーサが拒否した位置を飛ばし、元の JSON 配列での位置を診断に残す。
            while (rejectedIndex < parseDiagnosticCount &&
                   outReport.Diagnostics[rejectedIndex].DefinitionIndex == definitionIndex)
            {
                ++rejectedIndex;
                ++definitionIndex;
            }
            const SoundId id = definition.Id;
            const bool bDuplicate = m_Definitions.find(id) != m_Definitions.end();
            if (!bDuplicate && RegisterDefinition(std::move(definition)) == AudioResult::Success)
            {
                registeredIds.push_back(id);
            }
            else
            {
                SoundBankDiagnostic diagnostic;
                diagnostic.DefinitionIndex = definitionIndex;
                diagnostic.DefinitionName = id.ToString();
                diagnostic.Reason = bDuplicate ? SoundBankRejectReason::DuplicateId : SoundBankRejectReason::InvalidValue;
                diagnostic.Detail = bDuplicate ? TEXT("同じ Id の定義が既に登録されています") : TEXT("定義を登録できませんでした");
                outReport.Diagnostics.push_back(std::move(diagnostic));
                --outReport.LoadedDefinitionCount;
                ++outReport.RejectedDefinitionCount;
            }
            ++definitionIndex;
        }
        m_Banks.emplace(key, std::move(registeredIds));
        return AudioResult::Success;
    }

    AudioResult SoundSystem::UnloadBank(Core::Container::AnsiStringView bankLogicalPath)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        const auto bank = m_Banks.find(Core::Identity(bankLogicalPath));
        if (bank == m_Banks.end())
        {
            return AudioResult::InvalidState;
        }
        auto registeredIds = std::move(bank->second);
        m_Banks.erase(bank);
        for (SoundId id : registeredIds)
        {
            UnregisterDefinition(id);
        }
        return AudioResult::Success;
    }

    AudioResult SoundSystem::RegisterDefinition(SoundDefinition definition)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        if (!definition.Id.IsValid() || definition.Clips.empty() ||
            m_Definitions.find(definition.Id) != m_Definitions.end() ||
            static_cast<uint32_t>(definition.Category) >= kSoundCategoryCount ||
            (definition.bHasBus && static_cast<uint32_t>(definition.Bus) >= kAudioBusCount) ||
            !std::isfinite(definition.VolumeDb) || !std::isfinite(definition.VolumeJitterDb) ||
            definition.VolumeJitterDb < 0.0f || !std::isfinite(definition.PitchJitterSemitones) ||
            definition.PitchJitterSemitones < 0.0f || !std::isfinite(definition.DedupeRadius) ||
            definition.DedupeRadius < 0.0f || definition.Clips.size() > INT32_MAX)
        {
            return AudioResult::Rejected;
        }
        for (const SoundClip& clip : definition.Clips)
        {
            if (clip.IsStream() != definition.bStream)
            {
                return AudioResult::Rejected;
            }
        }
        const SoundId id = definition.Id;
        m_Definitions.emplace(id, std::move(definition));
        ++m_DefinitionVersion;
        m_DefinitionStates.emplace(id, DefinitionState{});
        return AudioResult::Success;
    }

    const SoundDefinition* SoundSystem::FindDefinition(SoundId id) const
    {
        const auto found = m_Definitions.find(id);
        return found != m_Definitions.end() ? &found->second : nullptr;
    }

    uint64_t SoundSystem::GetDefinitionVersion() const
    {
        return m_DefinitionVersion;
    }

    AudioResult SoundSystem::UnregisterDefinition(SoundId id)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        const auto definition = m_Definitions.find(id);
        if (definition == m_Definitions.end())
        {
            return AudioResult::InvalidState;
        }
        for (Instance& instance : m_Instances)
        {
            if (instance.bActive && instance.DefinitionId == id && !instance.bStopVoiceIssued)
            {
                // 登録解除は、進行中の長いフェードも最短の包絡へ置き換える。
                BeginStop(instance, SoundFade{kMinimumFadeSeconds, SoundFadeCurve::Linear});
            }
        }
        // 直接の登録解除後に同じ Id が再登録されても、古いバンクから解除しない。
        for (auto& bank : m_Banks)
        {
            auto& ids = bank.second;
            const auto found = std::find(ids.begin(), ids.end(), id);
            if (found != ids.end())
            {
                ids.erase(found);
            }
        }
        m_Definitions.erase(definition);
        ++m_DefinitionVersion;
        m_DefinitionStates.erase(id);
        return AudioResult::Success;
    }

    AudioResult SoundSystem::PlayGlobal(SoundId id, const SoundPlayParams& params, SoundInstanceHandle& outHandle)
    {
        return Play(id, Math::Vector3{}, true, params, outHandle);
    }

    AudioResult SoundSystem::PlayAt(SoundId id, const Math::Vector3& position,
                                    const SoundPlayParams& params, SoundInstanceHandle& outHandle)
    {
        return Play(id, position, false, params, outHandle);
    }

    AudioResult SoundSystem::PlayGlobalDormant(SoundId id, AudioBusId outputBus,
                                               const SoundPlayParams& params, SoundInstanceHandle& outHandle)
    {
        return Play(id, Math::Vector3{}, true, params, outHandle, UINT32_MAX, false, true, &outputBus);
    }

    AudioResult SoundSystem::PlayAtDormant(SoundId id, const Math::Vector3& position, AudioBusId outputBus,
                                           const SoundPlayParams& params, SoundInstanceHandle& outHandle)
    {
        return Play(id, position, false, params, outHandle, UINT32_MAX, false, true, &outputBus);
    }

    AudioResult SoundSystem::PlayAtClip(SoundId id, uint32_t clipIndex, const Math::Vector3& position,
                                        const SoundPlayParams& params, SoundInstanceHandle& outHandle)
    {
        return Play(id, position, false, params, outHandle, clipIndex, true);
    }

    AudioResult SoundSystem::CheckPlayAdmission(const SoundDefinition& definition, Instance& candidate,
                                                uint32_t forcedClipIndex, uint32_t& outStealIndex, uint32_t& outClipIndex)
    {
        outStealIndex = SoundInstanceHandle::InvalidIndex;
        const DefinitionState& state = m_DefinitionStates.at(definition.Id);
        if (state.bHasPlayed &&
            (m_TimeSeconds - state.LastPlayedSeconds) * 1000.0 < definition.CooldownMs)
        {
            ++m_Diagnostics.Voice.SuppressedByCooldownCount;
            return AudioResult::Rejected;
        }
        if (definition.DedupeRadius > 0.0f)
        {
            const double radiusSquared = static_cast<double>(definition.DedupeRadius) * definition.DedupeRadius;
            for (uint32_t index = 0; index < state.RecentPlayCount; ++index)
            {
                const RecentPlay& recent = state.RecentPlays[index];
                const bool bWithinWindow = definition.DedupeWindowMs == 0 ? recent.Frame == m_Frame :
                    (m_TimeSeconds - recent.TimeSeconds) * 1000.0 <= definition.DedupeWindowMs;
                if (!bWithinWindow)
                {
                    continue;
                }
                double distanceSquared = 0.0;
                if (!candidate.bGlobal && !recent.bGlobal)
                {
                    const double dx = static_cast<double>(candidate.Position.x) - recent.Position.x;
                    const double dy = static_cast<double>(candidate.Position.y) - recent.Position.y;
                    const double dz = static_cast<double>(candidate.Position.z) - recent.Position.z;
                    distanceSquared = dx * dx + dy * dy + dz * dz;
                }
                if (distanceSquared <= radiusSquared)
                {
                    ++m_Diagnostics.SuppressedByDedupeCount;
                    return AudioResult::Rejected;
                }
            }
        }

        uint32_t definitionCount = 0;
        uint32_t oldestIndex = SoundInstanceHandle::InvalidIndex;
        if (!candidate.bVirtual && definition.MaxInstances > 0)
        {
            for (uint32_t index = 0; index < m_Instances.size(); ++index)
            {
                const Instance& instance = m_Instances[index];
                if (!instance.bActive || instance.bVirtual || instance.DefinitionId != definition.Id)
                {
                    continue;
                }
                ++definitionCount;
                if (oldestIndex == SoundInstanceHandle::InvalidIndex ||
                    instance.PlaySequence < m_Instances[oldestIndex].PlaySequence)
                {
                    oldestIndex = index;
                }
            }
        }
        const bool bDefinitionFull = definition.MaxInstances > 0 && definitionCount >= definition.MaxInstances;
        if (bDefinitionFull && definition.LimitPolicy == SoundInstanceLimitPolicy::RejectNew)
        {
            ++m_Diagnostics.Voice.RejectedPlayCount;
            return AudioResult::Rejected;
        }

        const float volumeJitter = definition.VolumeJitterDb > 0.0f ?
            m_Generator.GetFloat(-definition.VolumeJitterDb, definition.VolumeJitterDb) : 0.0f;
        const float pitchJitter = definition.PitchJitterSemitones > 0.0f ?
            m_Generator.GetFloat(-definition.PitchJitterSemitones, definition.PitchJitterSemitones) : 0.0f;
        const uint32_t clipIndex = SelectClipIndex(static_cast<uint32_t>(definition.Clips.size()), forcedClipIndex, state.LastClipIndex);
        candidate.Clip = definition.Clips[clipIndex];
        candidate.BaseGain = std::pow(10.0f, (definition.VolumeDb + candidate.Clip.GetGainDb() + volumeJitter) / 20.0f);
        candidate.Params.PitchSemitones += pitchJitter;
        if (!IsValidVolume(candidate.BaseGain) || !IsValidVolume(GetVoiceVolume(candidate)) ||
            !std::isfinite(candidate.Params.PitchSemitones))
        {
            return AudioResult::InvalidState;
        }

        if (bDefinitionFull)
        {
            outStealIndex = oldestIndex;
        }
        else if (!candidate.bVirtual && GetPhysicalVoiceCount() >= m_Config.MaxConcurrentVoices)
        {
            // 新規は目標音量と最も新しい通し番号で、既存と同じ順序に入れる。
            const Instance* lowest = &candidate;
            uint32_t lowestIndex = SoundInstanceHandle::InvalidIndex;
            for (uint32_t index = 0; index < m_Instances.size(); ++index)
            {
                const Instance& instance = m_Instances[index];
                if (instance.bActive && !instance.bVirtual && IsLowerVoiceRank(instance, *lowest))
                {
                    lowest = &instance;
                    lowestIndex = index;
                }
            }
            if (lowestIndex == SoundInstanceHandle::InvalidIndex)
            {
                ++m_Diagnostics.Voice.RejectedPlayCount;
                return AudioResult::Rejected;
            }
            outStealIndex = lowestIndex;
        }
        outClipIndex = clipIndex;
        return AudioResult::Success;
    }

    bool SoundSystem::IsLowerVoiceRank(const Instance& left, const Instance& right)
    {
        if (left.Priority != right.Priority)
        {
            return left.Priority < right.Priority;
        }
        const float leftAudibility = left.BaseGain * left.Params.Volume * left.Gain;
        const float rightAudibility = right.BaseGain * right.Params.Volume * right.Gain;
        if (leftAudibility != rightAudibility)
        {
            return leftAudibility < rightAudibility;
        }
        return left.PlaySequence < right.PlaySequence;
    }

    AudioResult SoundSystem::StealInstance(uint32_t index)
    {
        Instance& instance = m_Instances[index];
        const AudioResult result = m_Service.AbortVoice(instance.Voice);
        if (result != AudioResult::Success && result != AudioResult::StaleHandle)
        {
            return result;
        }
        // 再登録で平滑化の値が既定に戻って音量が跳ぶため、声を手放すときだけ追跡を外す。
        UntrackVoice(instance);
        ReleaseSlot(index);
        ++m_Diagnostics.Voice.StolenVoiceCount;
        return AudioResult::Success;
    }

    void SoundSystem::RecordPlay(SoundId id, const Math::Vector3& position, bool bGlobal, uint32_t clipIndex)
    {
        DefinitionState& state = m_DefinitionStates.at(id);
        state.LastClipIndex = clipIndex;
        state.bHasPlayed = true;
        state.LastPlayedSeconds = m_TimeSeconds;
        state.RecentPlays[state.NextRecentPlay] = RecentPlay{m_TimeSeconds, m_Frame, position, bGlobal};
        state.NextRecentPlay = (state.NextRecentPlay + 1) % DefinitionState::RecentPlayCapacity;
        state.RecentPlayCount = std::min(state.RecentPlayCount + 1, DefinitionState::RecentPlayCapacity);
    }

    uint32_t SoundSystem::SelectClipIndex(uint32_t count, uint32_t forcedClipIndex, uint32_t lastClipIndex)
    {
        if (forcedClipIndex < count)
        {
            return forcedClipIndex;
        }
        if (count == 1)
        {
            return 0;
        }
        const bool bHasPrevious = lastClipIndex < count;
        const uint32_t selected = static_cast<uint32_t>(m_Generator.GetInt(0,
            static_cast<int32_t>(count - (bHasPrevious ? 2 : 1))));
        return bHasPrevious && selected >= lastClipIndex ? selected + 1 : selected;
    }

    void SoundSystem::PushNoiseEvent(const SoundDefinition& definition, const Math::Vector3& position, bool bGlobal,
                                     const SoundPlayParams& params)
    {
        if (m_NoiseQueue && definition.NoiseRadius > 0.0f)
        {
            // 途中のあふれで出来事を落とさないよう、振幅は倍精度で求めて float の最大有限値で頭打ちにする。
            const double amplitude = params.Volume <= 0.0f ? 0.0 :
                std::pow(10.0, static_cast<double>(definition.VolumeDb) / 20.0) * static_cast<double>(params.Volume);
            constexpr float maxLoudness = std::numeric_limits<float>::max();
            m_NoiseQueue->Push({
                .Position = bGlobal ? m_Listener.Position : position,
                .RadiusMeters = definition.NoiseRadius,
                .Loudness = amplitude >= maxLoudness ? maxLoudness : static_cast<float>(amplitude),
                .Category = definition.SoundClass,
                .SourceObjectId = params.OwnerKey,
                .SourceEntity = params.SourceEntity,
            });
        }
    }

    AudioResult SoundSystem::Play(SoundId id, const Math::Vector3& position, bool bGlobal,
                                  const SoundPlayParams& params, SoundInstanceHandle& outHandle, uint32_t forcedClipIndex,
                                  bool bRequirePhysicalVoice, bool bStartDormant, const AudioBusId* outputBusOverride)
    {
        outHandle = {};
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        const auto found = m_Definitions.find(id);
        if (found == m_Definitions.end() || !IsValidVolume(params.Volume) ||
            !std::isfinite(params.PitchSemitones) || !IsValidFade(params.FadeIn) || !IsFiniteVector(position) ||
            (outputBusOverride != nullptr && (*outputBusOverride == AudioBusId::Master || static_cast<uint32_t>(*outputBusOverride) >= kAudioBusCount)))
        {
            return AudioResult::InvalidState;
        }
        const SoundDefinition& definition = found->second;
        Instance instance;
        instance.DefinitionId = id;
        instance.DuckTag = params.DuckTag.IsValid() ? params.DuckTag : definition.DuckTag;
        instance.Params = params;
        instance.OwnerKey = params.OwnerKey;
        instance.Position = position;
        instance.bGlobal = bGlobal;
        instance.Category = definition.Category;
        instance.FadeOutMs = definition.FadeOutMs;
        instance.Priority = definition.Priority;
        instance.SoundClass = definition.SoundClass;
        instance.PlaySequence = UINT64_MAX;
        instance.bSpatial = !bGlobal && (params.Spatialization == AudioSpatialization::World3D ||
                                         definition.Spatial == SoundSpatialMode::ThreeD);
        if (instance.bSpatial)
        {
            if (params.Spatialization == AudioSpatialization::World3D)
            {
                instance.SpatialSettings = params.Spatial;
            }
            if (!IsValidEmitterSpatialSettings(instance.SpatialSettings))
            {
                return AudioResult::InvalidState;
            }
        }
        PushNoiseEvent(definition, position, bGlobal, params);
        if (instance.bSpatial)
        {
            instance.ComputeSpatial(m_Listener);
        }
        instance.bVirtualRequested = bStartDormant;
        // 休眠を指定して始める再生は呼び出し側が音量を細かく決めるので、Update でも ε 以下の差を省かない。
        instance.bExactVolume = bStartDormant;
        instance.bVirtual = instance.bVirtualByDistance || instance.bVirtualRequested;
        // 物理ボイスでの開始を求める要求は、休眠で始まるなら受付前に断る。
        if (bRequirePhysicalVoice && instance.bVirtual)
        {
            return AudioResult::Rejected;
        }
        uint32_t stealIndex;
        uint32_t clipIndex;
        const AudioResult admission = CheckPlayAdmission(definition, instance, forcedClipIndex, stealIndex, clipIndex);
        if (admission != AudioResult::Success)
        {
            return admission;
        }
        const float pitch = instance.Params.PitchSemitones;
        if (pitch > kAudioMaxVoicePitchSemitones)
        {
            return AudioResult::InvalidState;
        }
        // 休眠で始める場合も、ほかのボイスを奪う場合も、先に再生できるか確かめる。
        // 使えないクリップの番号も記録する。2 本のうち片方だけが使える場合、
        // その 1 本が鳴った後に使えない方だけを選び続けるのを防ぐ。
        if (!instance.Clip.IsValid())
        {
            m_DefinitionStates.at(id).LastClipIndex = clipIndex;
            return AudioResult::InvalidState;
        }
        ResolveVoiceLoop(definition, instance.Clip, instance.VoiceDesc);
        instance.bLoop = instance.VoiceDesc.bLoop;
        instance.VoiceDesc.MaxPitchSemitones =
            std::min(std::max(12.0f, pitch) + (instance.bSpatial ? 12.0f : 0.0f), kAudioMaxVoicePitchSemitones);
        // 3D の声だけリバーブへ送る。量は仮。
        instance.VoiceDesc.ReverbSendGain = instance.bSpatial ? 1.0f : 0.0f;
        if (instance.bSpatial)
        {
            instance.MaxFrequencyRatio = std::exp2(instance.VoiceDesc.MaxPitchSemitones / 12.0f);
        }
        instance.VoiceDesc.OutputBus = outputBusOverride != nullptr ? *outputBusOverride : ResolveOutputBus(definition, instance.Clip);
        instance.Format = instance.Clip.GetFormat();
        instance.FrameCount = instance.Clip.GetFrameCount();
        uint64_t pcmBytes;
        if (instance.Clip.IsStream())
        {
            instance.StreamAudio = instance.Clip.GetStream()->GetCookedAudio();
            pcmBytes = GetStreamChunkBytes(instance.Format);
        }
        else
        {
            instance.PcmBlob = instance.Clip.GetPayloadBlob();
            pcmBytes = instance.PcmBlob.GetSize();
        }
        if (!IsPlayableVoiceDesc(instance.FrameCount, pcmBytes, instance.VoiceDesc))
        {
            m_DefinitionStates.at(id).LastClipIndex = clipIndex;
            return AudioResult::InvalidState;
        }
        if (instance.bSpatial && instance.Format.ChannelCount == 2)
        {
            m_DefinitionStates.at(id).LastClipIndex = clipIndex;
            return AudioResult::Rejected;
        }
        instance.FadeSeconds = ResolveFadeSeconds(params.FadeIn, definition.FadeInMs, false);
        instance.Gain = instance.FadeSeconds > 0.0f ? 0.0f : 1.0f;
        instance.FadeStartGain = instance.Gain;
        instance.FadeCurve = params.FadeIn.Curve;
        if (!IsValidVolume(GetVoiceVolume(instance)))
        {
            return AudioResult::InvalidState;
        }
        if (stealIndex != SoundInstanceHandle::InvalidIndex)
        {
            const AudioResult result = StealInstance(stealIndex);
            if (result != AudioResult::Success)
            {
                return result;
            }
        }

        if (!instance.bVirtual)
        {
            const AudioResult result = StartInstanceVoice(instance, 0);
            if (result != AudioResult::Success)
            {
                return result;
            }
        }

        const uint32_t index = AcquireSlot();
        instance.Generation = m_Instances[index].Generation;
        instance.bActive = true;
        instance.PlaySequence = ++m_PlaySequence;
        m_Instances[index] = std::move(instance);
        ++m_Diagnostics.ActiveInstanceCount;
        if (m_Instances[index].bVirtual)
        {
            ++m_Diagnostics.Voice.VirtualVoiceCount;
        }
        outHandle = SoundInstanceHandle{index, m_Instances[index].Generation};
        RecordPlay(id, position, bGlobal, clipIndex);
        return AudioResult::Success;
    }

    AudioResult SoundSystem::StartInstanceVoice(Instance& instance, uint64_t startFrame)
    {
        AudioVoiceDesc desc = instance.VoiceDesc;
        desc.StartFrame = startFrame;
        const float volume = GetVoiceVolume(instance);
        AudioResult result = instance.Clip.IsStream()
            ? m_Service.CreateStreamVoice(instance.Clip.GetStream(), desc, instance.Voice)
            : m_Service.CreateVoice(instance.Clip.GetPcmClip(), desc, instance.Voice);
        if (result == AudioResult::Success)
        {
            result = m_Service.SetVoiceVolume(instance.Voice, volume);
        }
        if (result == AudioResult::Success && instance.bSpatial)
        {
            const AudioSpatialResult spatial = instance.ComputeSpatial(m_Listener);
            result = m_Service.SetVoiceOutputGains(instance.Voice, spatial.LeftGain, spatial.RightGain);
            if (result == AudioResult::Success)
            {
                instance.LastLeftGain = spatial.LeftGain;
                instance.LastRightGain = spatial.RightGain;
                const float ratio = GetInstanceFrequencyRatio(instance);
                result = m_Service.SetVoiceFrequencyRatio(instance.Voice, ratio);
                if (result == AudioResult::Success)
                {
                    instance.LastFrequencyRatio = ratio;
                }
            }
        }
        else if (result == AudioResult::Success)
        {
            result = m_Service.SetVoicePitch(instance.Voice, instance.Params.PitchSemitones);
        }
        if (result == AudioResult::Success)
        {
            result = ApplyWorldVoicePause(instance);
        }
        if (result == AudioResult::Success)
        {
            result = m_Service.StartVoice(instance.Voice);
        }
        if (result != AudioResult::Success)
        {
            if (instance.Voice.IsValid())
            {
                UntrackVoice(instance);
                m_Service.AbortVoice(instance.Voice);
                instance.Voice = {};
                instance.bPausedByScope = false;
            }
            return result;
        }

        instance.LastVoiceVolume = volume;
        TrackVoiceIfSpatial(instance);
        return AudioResult::Success;
    }

    void SoundSystem::TrackVoiceIfSpatial(const Instance& instance)
    {
        if (m_Occlusion && instance.UsesOcclusionEvaluator() && instance.Voice.IsValid() && !instance.bStopVoiceIssued)
        {
            m_Occlusion->TrackVoiceAcoustics(instance.Voice, instance.Position, instance.SoundClass, instance.Priority);
        }
    }

    void SoundSystem::UntrackVoice(const Instance& instance)
    {
        if (m_Occlusion && instance.Voice.IsValid())
        {
            m_Occlusion->UntrackVoice(instance.Voice);
        }
    }

    uint32_t SoundSystem::GetPhysicalVoiceCount() const
    {
        return m_Diagnostics.ActiveInstanceCount - m_Diagnostics.Voice.VirtualVoiceCount;
    }

    void SoundSystem::VirtualizeInstance(Instance& instance)
    {
        const AudioResult result = m_Service.AbortVoice(instance.Voice);
        if (result != AudioResult::Success && result != AudioResult::StaleHandle)
        {
            AudioVoiceState state = AudioVoiceState::Destroyed;
            if (m_Service.GetVoiceState(instance.Voice, state) == AudioResult::Success &&
                state != AudioVoiceState::Quarantined)
            {
                // 停止に失敗して鳴り続けるボイスと遮蔽の追跡記録を保持し、次の Update で休眠を再び試す。
                return;
            }
        }
        // 奪取と同じく、声を手放すときだけ追跡を外す。
        UntrackVoice(instance);
        instance.Voice = {};
        instance.bPausedByScope = false;
        instance.bVirtual = true;
        ++m_Diagnostics.Voice.VirtualVoiceCount;
        ++m_Diagnostics.Voice.VirtualizeCount;
    }

    void SoundSystem::TryDevirtualizeInstance(Instance& instance)
    {
        if (!IsValidVolume(GetVoiceVolume(instance)) || GetPhysicalVoiceCount() >= m_Config.MaxConcurrentVoices)
        {
            return;
        }
        const auto definition = m_Definitions.find(instance.DefinitionId);
        if (definition != m_Definitions.end() && definition->second.MaxInstances > 0)
        {
            uint32_t definitionCount = 0;
            for (const Instance& other : m_Instances)
            {
                if (other.bActive && !other.bVirtual && other.DefinitionId == instance.DefinitionId)
                {
                    ++definitionCount;
                    if (definitionCount >= definition->second.MaxInstances)
                    {
                        return;
                    }
                }
            }
        }
        if (!instance.Clip.IsValid() || instance.Clip.GetFrameCount() != instance.FrameCount)
        {
            instance.Clip = instance.Clip.IsStream()
                ? SoundClip(Core::Container::MakeShared<AudioStreamResource>(instance.StreamAudio))
                : SoundClip(Core::Container::MakeShared<AudioClipResource>(instance.PcmBlob, instance.Format, instance.FrameCount));
        }
        if (StartInstanceVoice(instance, GetResumeFrame(instance)) == AudioResult::Success)
        {
            instance.bVirtual = false;
            --m_Diagnostics.Voice.VirtualVoiceCount;
            ++m_Diagnostics.Voice.DevirtualizeCount;
        }
    }

    float SoundSystem::GetInstanceFrequencyRatio(const Instance& instance) const
    {
        if (instance.bSpatial)
        {
            return GetSpatialFrequencyRatio(instance.Params.PitchSemitones, instance.DopplerRatio, instance.MaxFrequencyRatio);
        }
        const float maxRatio = std::exp2(instance.VoiceDesc.MaxPitchSemitones / 12.0f);
        return std::clamp(std::exp2(instance.Params.PitchSemitones / 12.0f), kAudioMinVoiceFrequencyRatio, maxRatio);
    }

    uint64_t SoundSystem::Instance::GetPlaybackEndFrame() const
    {
        if (FrameCount == 0)
        {
            return 0;
        }
        if (VoiceDesc.bLoop && VoiceDesc.LoopLengthFrames != 0)
        {
            return VoiceDesc.LoopBeginFrame + VoiceDesc.LoopLengthFrames;
        }
        return FrameCount;
    }

    bool SoundSystem::AdvancePlayFrame(Instance& instance, float deltaSeconds) const
    {
        const double endFrame = static_cast<double>(instance.GetPlaybackEndFrame());
        if (endFrame == 0.0)
        {
            return false;
        }
        instance.PlayFrame += static_cast<double>(deltaSeconds) * instance.Format.SampleRate *
                              GetInstanceFrequencyRatio(instance);
        if (instance.PlayFrame < endFrame)
        {
            return false;
        }
        if (instance.VoiceDesc.bLoop)
        {
            const double beginFrame = static_cast<double>(instance.VoiceDesc.LoopBeginFrame);
            instance.PlayFrame = beginFrame + std::fmod(instance.PlayFrame - beginFrame, endFrame - beginFrame);
            return false;
        }
        instance.PlayFrame = endFrame;
        return true;
    }

    uint64_t SoundSystem::GetResumeFrame(const Instance& instance) const
    {
        const uint64_t endFrame = instance.GetPlaybackEndFrame();
        if (endFrame == 0 || !std::isfinite(instance.PlayFrame) || instance.PlayFrame <= 0.0)
        {
            return 0;
        }
        if (instance.PlayFrame >= static_cast<double>(endFrame))
        {
            return endFrame - 1;
        }
        return static_cast<uint64_t>(instance.PlayFrame);
    }

    float SoundSystem::ResolveFadeSeconds(const SoundFade& fade, uint32_t defaultMs, bool bStopping)
    {
        const float requested = fade.Seconds < 0.0f ? static_cast<float>(defaultMs) / 1000.0f : fade.Seconds;
        if ((bStopping || requested > 0.0f) && requested < kMinimumFadeSeconds)
        {
            ++m_Diagnostics.ClampedFadeCount;
            m_Diagnostics.LastClampedFadeRequestedSeconds = requested;
            m_Diagnostics.LastClampedFadeAppliedSeconds = kMinimumFadeSeconds;
            return kMinimumFadeSeconds;
        }
        return requested;
    }

    void SoundSystem::BeginStop(Instance& instance, const SoundFade& fade)
    {
        instance.bStopRequested = true;
        instance.FadeStartGain = instance.Gain;
        instance.FadeSeconds = ResolveFadeSeconds(fade, instance.FadeOutMs, true);
        instance.FadeElapsedSeconds = 0.0;
        instance.FadeCurve = fade.Curve;
    }

    AudioResult SoundSystem::Stop(SoundInstanceHandle handle, const SoundFade& fade)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (instance->bStopRequested)
        {
            return AudioResult::AlreadyInState;
        }
        if (!IsValidFade(fade))
        {
            return AudioResult::InvalidState;
        }
        BeginStop(*instance, fade);
        return AudioResult::Success;
    }

    AudioResult SoundSystem::StopOwner(uint64_t ownerKey, const SoundFade& fade)
    {
        if (!IsOwnerThread() || m_bShutdown || ownerKey == 0 || !IsValidFade(fade))
        {
            return AudioResult::InvalidState;
        }
        for (Instance& instance : m_Instances)
        {
            if (instance.bActive && instance.OwnerKey == ownerKey && !instance.bStopRequested)
            {
                BeginStop(instance, fade);
            }
        }
        return AudioResult::Success;
    }

    AudioResult SoundSystem::ReleaseOwner(uint64_t ownerKey, const SoundFade& fade)
    {
        if (!IsOwnerThread() || m_bShutdown || ownerKey == 0 || !IsValidFade(fade))
        {
            return AudioResult::InvalidState;
        }
        for (Instance& instance : m_Instances)
        {
            if (!instance.bActive || instance.OwnerKey != ownerKey)
            {
                continue;
            }
            if (instance.bLoop)
            {
                if (!instance.bStopRequested)
                {
                    BeginStop(instance, fade);
                }
            }
            else
            {
                instance.OwnerKey = 0;
                instance.Params.OwnerKey = 0;
            }
        }
        return AudioResult::Success;
    }

    float SoundSystem::GetVoiceVolume(const Instance& instance) const
    {
        float volume = instance.BaseGain * instance.Params.Volume * instance.Gain;
        if (!m_Mixer)
        {
            volume = volume * m_CategoryVolumes[static_cast<uint32_t>(instance.Category)] * m_MasterVolume;
        }
        return volume * instance.SpatialVolumeScale;
    }

    AudioResult SoundSystem::ApplyVolume(Instance& instance, bool bExact)
    {
        const float volume = GetVoiceVolume(instance);
        if (!IsValidVolume(volume))
        {
            return AudioResult::InvalidState;
        }
        // 環境音のミキサーが送った音量は、減衰後の差が ε 以下でも反映する。
        if (instance.bVirtual || volume == instance.LastVoiceVolume ||
            (!bExact && instance.bSpatial && volume != 0.0f &&
             std::fabs(volume - instance.LastVoiceVolume) <= kAudioSpatialParameterEpsilon))
        {
            return AudioResult::Success;
        }
        const AudioResult result = m_Service.SetVoiceVolume(instance.Voice, volume);
        if (result == AudioResult::Success)
        {
            instance.LastVoiceVolume = volume;
        }
        return result;
    }

    AudioSpatialResult SoundSystem::Instance::ComputeSpatial(const AudioListenerState& listener)
    {
        const AudioSpatialResult spatial = ComputeAudioSpatial(listener, Position, Velocity, SpatialSettings);
        // 帯の内側では直前の距離判定を維持する。
        if (spatial.Distance > SpatialSettings.MaxDistance * kSoundVirtualEnterDistanceScale)
        {
            bVirtualByDistance = true;
        }
        else if (spatial.Distance <= SpatialSettings.MaxDistance)
        {
            bVirtualByDistance = false;
        }
        SpatialVolumeScale = spatial.RearVolumeScale;
        RearHighFrequencyFactor = spatial.RearHighFrequencyFactor;
        DopplerRatio = spatial.DopplerRatio;
        return spatial;
    }

    void SoundSystem::UpdateSpatial(Instance& instance, float deltaSeconds)
    {
        instance.Velocity = instance.bHasPendingPosition && deltaSeconds > 0.0f ?
            (instance.PendingPosition - instance.Position) / deltaSeconds : Math::Vector3{};
        if (instance.bHasPendingPosition)
        {
            instance.Position = instance.PendingPosition;
            instance.bHasPendingPosition = false;
            if (m_Occlusion && instance.UsesOcclusionEvaluator() && !instance.bVirtual && instance.Voice.IsValid())
            {
                m_Occlusion->SetVoiceSourcePosition(instance.Voice, instance.Position);
            }
        }

        const AudioSpatialResult spatial = instance.ComputeSpatial(m_Listener);
        if (instance.bVirtual)
        {
            return;
        }
        if (std::fabs(spatial.LeftGain - instance.LastLeftGain) > kAudioSpatialParameterEpsilon ||
            std::fabs(spatial.RightGain - instance.LastRightGain) > kAudioSpatialParameterEpsilon)
        {
            if (m_Service.SetVoiceOutputGains(instance.Voice, spatial.LeftGain, spatial.RightGain) == AudioResult::Success)
            {
                instance.LastLeftGain = spatial.LeftGain;
                instance.LastRightGain = spatial.RightGain;
            }
        }
        const float ratio = GetSpatialFrequencyRatio(instance.Params.PitchSemitones, instance.DopplerRatio,
                                                     instance.MaxFrequencyRatio);
        if (std::fabs(ratio - instance.LastFrequencyRatio) > kAudioSpatialParameterEpsilon &&
            m_Service.SetVoiceFrequencyRatio(instance.Voice, ratio) == AudioResult::Success)
        {
            instance.LastFrequencyRatio = ratio;
        }
    }

    void SoundSystem::SetNoiseQueue(AudioNoiseQueue* queue)
    {
        if (IsOwnerThread() && !m_bShutdown)
        {
            m_NoiseQueue = queue;
        }
    }

    void SoundSystem::SetAudioOcclusion(IAudioOcclusion* occlusion)
    {
        if (!IsOwnerThread() || m_bShutdown || m_Occlusion == occlusion)
        {
            return;
        }
        if (m_Occlusion)
        {
            for (const Instance& instance : m_Instances)
            {
                if (instance.UsesOcclusionEvaluator())
                {
                    UntrackVoice(instance);
                }
            }
        }
        m_Occlusion = occlusion;
        if (m_Occlusion)
        {
            for (const Instance& instance : m_Instances)
            {
                TrackVoiceIfSpatial(instance);
            }
        }
    }

    void SoundSystem::SetListener(const AudioListenerState& listener)
    {
        if (IsOwnerThread() && !m_bShutdown && IsFiniteVector(listener.Position) && IsFiniteVector(listener.Right) &&
            IsFiniteVector(listener.Up) && IsFiniteVector(listener.Forward) && IsFiniteVector(listener.Velocity))
        {
            m_Listener = listener;
        }
    }

    void SoundSystem::OnBackendDeviceLost()
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return;
        }
        for (Instance& instance : m_Instances)
        {
            if (instance.bActive && !instance.bVirtual && instance.bLoop &&
                !instance.bStopRequested && !instance.bStopVoiceIssued)
            {
                VirtualizeInstance(instance);
            }
        }
    }

    void SoundSystem::Update(float deltaSeconds)
    {
        if (!IsOwnerThread() || m_bShutdown || !std::isfinite(deltaSeconds) || deltaSeconds < 0.0f)
        {
            return;
        }
        m_TimeSeconds += deltaSeconds;
        ++m_Frame;
        // 終端通知を先に回収し、破棄済みの物理ボイスにはパラメータを送らない。
        for (uint32_t index = 0; index < m_Instances.size(); ++index)
        {
            Instance& instance = m_Instances[index];
            if (!instance.bActive || instance.bVirtual)
            {
                continue;
            }
            AudioVoiceState state = AudioVoiceState::Destroyed;
            const AudioResult result = m_Service.GetVoiceState(instance.Voice, state);
            if (result == AudioResult::StaleHandle)
            {
                UntrackVoice(instance);
                ReleaseSlot(index);
            }
            else if (result == AudioResult::Success && state == AudioVoiceState::Drained)
            {
                UntrackVoice(instance);
                const AudioResult destroyed = m_Service.DestroyVoice(instance.Voice);
                if (destroyed == AudioResult::Success || destroyed == AudioResult::StaleHandle)
                {
                    ReleaseSlot(index);
                }
            }
        }
        for (uint32_t index = 0; index < m_Instances.size(); ++index)
        {
            Instance& instance = m_Instances[index];
            if (!instance.bActive)
            {
                continue;
            }
            if (!instance.bStopRequested && (m_PauseScope == SoundPauseScope::All ||
                (m_PauseScope == SoundPauseScope::World && IsWorldBus(instance.VoiceDesc.OutputBus))))
            {
                continue;
            }
            instance.AgeSeconds += deltaSeconds;
            if (instance.bStopVoiceIssued)
            {
                continue;
            }
            if (instance.bVirtual && instance.bStopRequested)
            {
                ReleaseSlot(index);
                continue;
            }
            const bool bReachedEnd = AdvancePlayFrame(instance, deltaSeconds);
            if (instance.bVirtual && bReachedEnd)
            {
                ReleaseSlot(index);
                continue;
            }
            if (instance.bSpatial)
            {
                UpdateSpatial(instance, deltaSeconds);
            }
            if (instance.FadeSeconds > 0.0f)
            {
                instance.FadeElapsedSeconds += deltaSeconds;
                const float t = static_cast<float>(std::min(1.0,
                    instance.FadeElapsedSeconds / static_cast<double>(instance.FadeSeconds)));
                if (instance.bStopRequested)
                {
                    instance.Gain = instance.FadeStartGain *
                        (instance.FadeCurve == SoundFadeCurve::EqualPower ? std::sqrt(1.0f - t) : 1.0f - t);
                }
                else if (instance.FadeCurve == SoundFadeCurve::EqualPower)
                {
                    const float startSquared = instance.FadeStartGain * instance.FadeStartGain;
                    instance.Gain = std::sqrt(startSquared + (1.0f - startSquared) * t);
                }
                else
                {
                    instance.Gain = instance.FadeStartGain + (1.0f - instance.FadeStartGain) * t;
                }
            }
            ApplyVolume(instance, instance.bExactVolume);
            if (!instance.bStopRequested)
            {
                const bool bWantsVirtual = instance.bVirtualByDistance || instance.bVirtualRequested;
                if (bWantsVirtual && !instance.bVirtual)
                {
                    VirtualizeInstance(instance);
                }
                else if (!bWantsVirtual && instance.bVirtual)
                {
                    TryDevirtualizeInstance(instance);
                }
            }
            else if (instance.FadeElapsedSeconds >= instance.FadeSeconds)
            {
                // 失敗時も再送しない。以後の物理寿命はサービスの終端通知と終了処理が持つ。
                instance.bStopVoiceIssued = true;
                UntrackVoice(instance);
                m_Service.StopVoice(instance.Voice);
            }
        }

        if (m_Mixer)
        {
            AudioMixerActivity activity;
            for (const Instance& instance : m_Instances)
            {
                if (!instance.bActive || instance.bVirtual || instance.bStopVoiceIssued)
                {
                    continue;
                }
                ++activity.ActiveInstancesPerBus[static_cast<uint32_t>(instance.VoiceDesc.OutputBus)];
                auto& tags = activity.ActiveDuckTags;
                if (instance.DuckTag.IsValid() && std::find(tags.begin(), tags.end(), instance.DuckTag) == tags.end())
                {
                    tags.push_back(instance.DuckTag);
                }
            }
            m_Mixer->Update(deltaSeconds, activity);
        }
    }

    AudioResult SoundSystem::SetVolume(SoundInstanceHandle handle, float volume)
    {
        return SetVolumeImpl(handle, volume, false);
    }

    AudioResult SoundSystem::SetVolumeExact(SoundInstanceHandle handle, float volume)
    {
        return SetVolumeImpl(handle, volume, true);
    }

    AudioResult SoundSystem::SetVolumeImpl(SoundInstanceHandle handle, float volume, bool bExact)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (!IsValidVolume(volume) || instance->bStopVoiceIssued)
        {
            return AudioResult::InvalidState;
        }
        const float previous = instance->Params.Volume;
        instance->Params.Volume = volume;
        const AudioResult result = ApplyVolume(*instance, bExact);
        if (result != AudioResult::Success)
        {
            instance->Params.Volume = previous;
        }
        return result;
    }

    AudioResult SoundSystem::SetPitch(SoundInstanceHandle handle, float semitones)
    {
        return SetPitchImpl(handle, semitones, false);
    }

    AudioResult SoundSystem::SetPitchExact(SoundInstanceHandle handle, float semitones)
    {
        return SetPitchImpl(handle, semitones, true);
    }

    AudioResult SoundSystem::SetPitchImpl(SoundInstanceHandle handle, float semitones, bool bExact)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (!std::isfinite(semitones))
        {
            return AudioResult::InvalidState;
        }
        if (instance->bVirtual)
        {
            instance->Params.PitchSemitones = semitones;
            return AudioResult::Success;
        }
        if (instance->bSpatial)
        {
            const float ratio = GetSpatialFrequencyRatio(semitones, instance->DopplerRatio, instance->MaxFrequencyRatio);
            // 環境音のミキサーが送ったピッチは、周波数比が完全に一致するときだけ更新を省く。
            const bool bUnchanged = bExact ? ratio == instance->LastFrequencyRatio
                                           : std::fabs(ratio - instance->LastFrequencyRatio) <= kAudioSpatialParameterEpsilon;
            if (bUnchanged)
            {
                instance->Params.PitchSemitones = semitones;
                return AudioResult::Success;
            }
            const AudioResult result = m_Service.SetVoiceFrequencyRatio(instance->Voice, ratio);
            if (result == AudioResult::Success)
            {
                instance->Params.PitchSemitones = semitones;
                instance->LastFrequencyRatio = ratio;
            }
            return result;
        }
        const AudioResult result = m_Service.SetVoicePitch(instance->Voice, semitones);
        if (result == AudioResult::Success)
        {
            instance->Params.PitchSemitones = semitones;
        }
        return result;
    }

    AudioResult SoundSystem::SetEmitterPosition(SoundInstanceHandle handle, const Math::Vector3& position)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (!instance->bSpatial || instance->bStopVoiceIssued || !IsFiniteVector(position))
        {
            return AudioResult::InvalidState;
        }
        instance->PendingPosition = position;
        instance->bHasPendingPosition = true;
        return AudioResult::Success;
    }

    AudioResult SoundSystem::SetInstanceAudible(SoundInstanceHandle handle, bool bAudible)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (instance->bStopRequested)
        {
            return AudioResult::InvalidState;
        }
        const bool bRequestVirtual = !bAudible;
        if (instance->bVirtualRequested == bRequestVirtual)
        {
            return AudioResult::AlreadyInState;
        }
        instance->bVirtualRequested = bRequestVirtual;
        return AudioResult::Success;
    }

    AudioResult SoundSystem::SetInstanceResumePhase(SoundInstanceHandle handle, float phase01)
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return AudioResult::InvalidState;
        }
        Instance* instance = Resolve(handle);
        if (instance == nullptr)
        {
            return AudioResult::StaleHandle;
        }
        if (instance->bStopRequested || instance->bStopVoiceIssued || !instance->bLoop ||
            !instance->bVirtual || !std::isfinite(phase01))
        {
            return AudioResult::InvalidState;
        }
        const double beginFrame = static_cast<double>(instance->VoiceDesc.LoopBeginFrame);
        const double endFrame = static_cast<double>(instance->GetPlaybackEndFrame());
        if (endFrame <= beginFrame)
        {
            return AudioResult::InvalidState;
        }
        const double phase = std::clamp(static_cast<double>(phase01), 0.0, 1.0);
        instance->PlayFrame = std::min(beginFrame + phase * (endFrame - beginFrame), std::nextafter(endFrame, beginFrame));
        return AudioResult::Success;
    }

    bool SoundSystem::IsPlaying(SoundInstanceHandle handle) const
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return false;
        }
        const Instance* instance = Resolve(handle);
        return instance != nullptr && !instance->bStopRequested;
    }

    bool SoundSystem::IsAudible(SoundInstanceHandle handle) const
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return false;
        }
        const Instance* instance = Resolve(handle);
        return instance != nullptr && !instance->bStopVoiceIssued;
    }

    void SoundSystem::SetMasterVolume(float volume)
    {
        if (!IsOwnerThread() || m_bShutdown || !IsValidVolume(volume))
        {
            return;
        }
        if (m_Mixer)
        {
            m_Mixer->SetUserBusVolume(AudioBusId::Master, volume);
            return;
        }
        m_MasterVolume = volume;
    }

    float SoundSystem::GetMasterVolume() const
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return 0.0f;
        }
        return m_Mixer ? m_Mixer->GetUserBusVolume(AudioBusId::Master) : m_MasterVolume;
    }

    void SoundSystem::SetCategoryVolume(SoundCategory category, float volume)
    {
        if (!IsOwnerThread() || m_bShutdown || static_cast<uint32_t>(category) >= kSoundCategoryCount ||
            !IsValidVolume(volume))
        {
            return;
        }
        if (m_Mixer)
        {
            m_Mixer->SetUserBusVolume(GetCategoryBus(category), volume);
            return;
        }
        m_CategoryVolumes[static_cast<uint32_t>(category)] = volume;
    }

    float SoundSystem::GetCategoryVolume(SoundCategory category) const
    {
        if (!IsOwnerThread() || m_bShutdown || static_cast<uint32_t>(category) >= kSoundCategoryCount)
        {
            return 0.0f;
        }
        return m_Mixer ? m_Mixer->GetUserBusVolume(GetCategoryBus(category)) : m_CategoryVolumes[static_cast<uint32_t>(category)];
    }

    SoundSystemDiagnostics SoundSystem::GetDiagnostics() const
    {
        if (!IsOwnerThread() || m_bShutdown)
        {
            return {};
        }
        SoundSystemDiagnostics diagnostics = m_Diagnostics;
        diagnostics.Voice = m_Service.GetDiagnostics();
        diagnostics.Voice.StolenVoiceCount = m_Diagnostics.Voice.StolenVoiceCount;
        diagnostics.Voice.RejectedPlayCount = m_Diagnostics.Voice.RejectedPlayCount;
        diagnostics.Voice.SuppressedByCooldownCount = m_Diagnostics.Voice.SuppressedByCooldownCount;
        diagnostics.Voice.VirtualVoiceCount = m_Diagnostics.Voice.VirtualVoiceCount;
        diagnostics.Voice.VirtualizeCount = m_Diagnostics.Voice.VirtualizeCount;
        diagnostics.Voice.DevirtualizeCount = m_Diagnostics.Voice.DevirtualizeCount;
        return diagnostics;
    }

    void SoundSystem::GetSpatialVoices(Core::Container::VariableArray<AudioSpatialVoiceRecord>& outVoices) const
    {
        outVoices.clear();
        if (!IsOwnerThread() || m_bShutdown)
        {
            return;
        }

        for (uint32_t index = 0; index < m_Instances.size(); ++index)
        {
            const Instance& instance = m_Instances[index];
            if (!instance.bActive || !instance.bSpatial || instance.bVirtual || instance.bStopVoiceIssued || !instance.Voice.IsValid())
            {
                continue;
            }
            // サービスがこの世代の物理 voice を手放したら、次の Update を待たずに列挙から外す。
            AudioVoiceState state = AudioVoiceState::Destroyed;
            if (m_Service.GetVoiceState(instance.Voice, state) != AudioResult::Success ||
                state != AudioVoiceState::Playing)
            {
                continue;
            }
            outVoices.push_back(AudioSpatialVoiceRecord{
                .Instance = SoundInstanceHandle{index, instance.Generation},
                .Voice = instance.Voice,
                .EmitterPosition = instance.Position,
                .ListenerPosition = m_Listener.Position,
                .OcclusionMode = instance.SpatialSettings.OcclusionMode,
                .RearHighFrequencyFactor = instance.RearHighFrequencyFactor,
                .SoundClass = instance.SoundClass,
                .Priority = instance.Priority});
        }
    }

    AudioResult SoundSystem::Shutdown()
    {
        if (!IsOwnerThread())
        {
            return AudioResult::InvalidState;
        }
        if (m_bShutdown)
        {
            return AudioResult::AlreadyInState;
        }
        SetAudioOcclusion(nullptr);
        m_bShutdown = true;
        for (uint32_t index = 0; index < m_Instances.size(); ++index)
        {
            if (m_Instances[index].bActive)
            {
                ReleaseSlot(index);
            }
        }
        if (m_Mixer)
        {
            m_Mixer->ResetActivity();
        }
        m_Banks.clear();
        m_Definitions.clear();
        ++m_DefinitionVersion;
        m_DefinitionStates.clear();
        return AudioResult::Success;
    }

    uint32_t SoundSystem::AcquireSlot()
    {
        if (!m_FreeIndices.empty())
        {
            const uint32_t index = m_FreeIndices.back();
            m_FreeIndices.pop_back();
            return index;
        }
        const uint32_t index = static_cast<uint32_t>(m_Instances.size());
        m_Instances.emplace_back();
        return index;
    }

    void SoundSystem::ReleaseSlot(uint32_t index)
    {
        if (m_Instances[index].bVirtual)
        {
            --m_Diagnostics.Voice.VirtualVoiceCount;
        }
        const uint32_t generation = m_Instances[index].Generation;
        m_Instances[index] = Instance{};
        m_Instances[index].Generation = generation;
        --m_Diagnostics.ActiveInstanceCount;
        // 世代を使い切ったスロットは、古いハンドルとの一致を避けるため再利用しない。
        if (generation == UINT32_MAX)
        {
            return;
        }
        ++m_Instances[index].Generation;
        m_FreeIndices.push_back(index);
    }

    SoundSystem::Instance* SoundSystem::Resolve(SoundInstanceHandle handle)
    {
        return const_cast<Instance*>(std::as_const(*this).Resolve(handle));
    }

    const SoundSystem::Instance* SoundSystem::Resolve(SoundInstanceHandle handle) const
    {
        if (!handle.IsValid() || handle.Index >= m_Instances.size())
        {
            return nullptr;
        }
        const Instance& instance = m_Instances[handle.Index];
        return instance.bActive && instance.Generation == handle.Generation ? &instance : nullptr;
    }

    AudioResult SoundSystemTestAccess::LoadBankFromText(SoundSystem& system, Core::Container::AnsiStringView bankKey,
                                                        Core::Container::Span<const uint8_t> jsonBytes,
                                                        const SoundBankClipResolver& resolveClip, SoundBankLoadReport& outReport)
    {
        return system.LoadBankFromText(bankKey, jsonBytes, resolveClip, outReport);
    }

    bool SoundSystemTestAccess::PrepareInstanceGenerationWrap(SoundSystem& system, SoundInstanceHandle& handle)
    {
        if (!system.IsOwnerThread() || system.m_bShutdown)
        {
            return false;
        }
        SoundSystem::Instance* instance = system.Resolve(handle);
        if (instance == nullptr)
        {
            return false;
        }
        instance->Generation = UINT32_MAX;
        handle.Generation = UINT32_MAX;
        return true;
    }

    VoiceHandle SoundSystemTestAccess::GetVoiceHandle(const SoundSystem& system, SoundInstanceHandle handle)
    {
        if (!system.IsOwnerThread() || system.m_bShutdown)
        {
            return {};
        }
        const SoundSystem::Instance* instance = system.Resolve(handle);
        return instance != nullptr ? instance->Voice : VoiceHandle{};
    }
} // namespace NorvesLib::Modules::Audio::Private
