// 名前付きの音のイベントを定義から引き、指定された位置または全体で一度だけ鳴らす。
#include "Audio/AudioEventBindingImpl.h"

#include "Audio/AudioClipResource.h"
#include "Audio/SoundSystem.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    void AudioEventBindingImpl::SetSoundSystem(SoundSystem* soundSystem)
    {
        m_SoundSystem = soundSystem;
    }

    void AudioEventBindingImpl::Update(float)
    {
        if (m_bHasPending)
        {
            m_Active = std::move(m_Pending);
            m_Pending = {};
            m_bHasPending = false;
            m_bHasActive = true;
            m_WarnedNames.clear();
            ++m_Diagnostics.AppliedReloadCount;
        }
    }

    void AudioEventBindingImpl::Shutdown()
    {
        m_SoundSystem = nullptr;
    }

    AudioEventSoundInfo AudioEventBindingImpl::FindSound(SoundId id) const
    {
        const auto* definition = m_SoundSystem->FindDefinition(id);
        if (!definition)
        {
            return {};
        }
        const bool hasStereoClip = std::any_of(definition->Clips.begin(), definition->Clips.end(), [](const auto& clip) {
            return clip && clip->IsValid() && clip->GetFormat().ChannelCount == 2;
        });
        return {true, hasStereoClip};
    }

    AudioResult AudioEventBindingImpl::Reload(Core::Container::Span<const uint8_t> jsonBytes, AudioEventReloadReport& outReport)
    {
        if (!m_SoundSystem)
        {
            outReport = {};
            outReport.Diagnostics.push_back({AudioEventRejectReason::NoSoundSystem, {}, "音の参照を検査するサウンドシステムがありません"});
        }
        else if (ParseAudioEventDefinition(jsonBytes, *this, m_Pending, outReport))
        {
            m_bHasPending = true;
            return AudioResult::Success;
        }

        ++m_Diagnostics.RejectedReloadCount;
        LOG_WARNING_F("AUDIO_EVENT_RELOAD_REJECTED diagnostics=%zu path=%s detail=%s 音のイベントの定義を拒否しました",
                      outReport.Diagnostics.size(), outReport.Diagnostics.front().Path.c_str(),
                      outReport.Diagnostics.front().Detail.c_str());
        return AudioResult::Rejected;
    }

    AudioResult AudioEventBindingImpl::Post(Core::Identity eventName, const Math::Vector3& position, uint64_t ownerKey)
    {
        ++m_Diagnostics.PostedCount;
        if (!m_bHasActive)
        {
            ++m_Diagnostics.DroppedNoDefinitionCount;
            return AudioResult::InvalidState;
        }

        const auto* entry = m_Active.Find(eventName);
        if (!entry)
        {
            ++m_Diagnostics.UnknownEventCount;
            m_Diagnostics.LastUnknownEvent = eventName.ToString();
            if (m_WarnedNames.insert(eventName.GetHash()).second)
            {
                LOG_WARNING_F("AUDIO_EVENT_UNKNOWN name=%s 未登録の音のイベントを無音にしました",
                              m_Diagnostics.LastUnknownEvent.c_str());
            }
            return AudioResult::Rejected;
        }
        if (!m_SoundSystem)
        {
            ++m_Diagnostics.PlayFailedCount;
            return AudioResult::InvalidState;
        }

        SoundPlayParams params;
        params.Volume = std::pow(10.0f, entry->VolumeDb / 20.0f);
        params.PitchSemitones = entry->PitchSemitones;
        params.OwnerKey = ownerKey;
        params.DuckTag = entry->DuckTag;

        SoundInstanceHandle handle;
        AudioResult result;
        if (entry->bSpatial)
        {
            params.Spatialization = AudioSpatialization::World3D;
            params.Spatial = {};
            result = m_SoundSystem->PlayAt(entry->Sound, position, params, handle);
        }
        else
        {
            result = m_SoundSystem->PlayGlobal(entry->Sound, params, handle);
        }

        if (result == AudioResult::Success)
        {
            ++m_Diagnostics.PlayedCount;
        }
        else
        {
            ++m_Diagnostics.PlayFailedCount;
        }
        return result;
    }

    bool AudioEventBindingImpl::HasActiveDefinition() const
    {
        return m_bHasActive;
    }

    AudioEventRuntimeDiagnostics AudioEventBindingImpl::GetDiagnostics() const
    {
        return m_Diagnostics;
    }
} // namespace NorvesLib::Modules::Audio::Private
