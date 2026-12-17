// 枠番号と世代で再生要求をプレイヤーに結び付け、終了した順に枠を再利用する。
#include "Cinematic/CutscenePlaybackRegistry.h"

#include "Cinematic/CutscenePlayer.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        uint32_t NextGeneration(uint32_t generation)
        {
            return generation == UINT32_MAX ? 1 : generation + 1;
        }

        CutsceneEndReason GetEndReason(CutscenePlayerState state)
        {
            switch (state)
            {
            case CutscenePlayerState::Finished: return CutsceneEndReason::Finished;
            case CutscenePlayerState::Skipped: return CutsceneEndReason::Skipped;
            default: return CutsceneEndReason::Aborted;
            }
        }
    } // namespace

    void CutscenePlaybackRegistry::SetGameModeId(Core::GameMode::GameModeId id)
    {
        m_GameModeId = id;
    }

    bool CutscenePlaybackRegistry::TryGetGameModeId(Core::GameMode::GameModeId& outId) const
    {
        if (!m_GameModeId.IsValid())
        {
            return false;
        }
        outId = m_GameModeId;
        return true;
    }

    CutscenePlaybackHandle CutscenePlaybackRegistry::Request(const Core::Identity& cutsceneId)
    {
        uint32_t index = m_UsedSlots;
        if (m_UsedSlots < MaxSlots)
        {
            ++m_UsedSlots;
        }
        else
        {
            for (uint32_t i = 0; i < MaxSlots; ++i)
            {
                const auto& slot = m_Slots[i];
                if (slot.State == CutscenePlaybackState::Ended &&
                    (index == MaxSlots || slot.Order < m_Slots[index].Order))
                {
                    index = i;
                }
            }
            if (index == MaxSlots)
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_PLAYBACK stage=request_full limit=%u 全枠が使用中のため、再生を要求できません。", MaxSlots);
                return {};
            }
            m_Slots[index].Generation = NextGeneration(m_Slots[index].Generation);
        }

        auto& slot = m_Slots[index];
        slot = PlaybackSlot{.CutsceneId = cutsceneId, .Generation = slot.Generation};
        m_LatestRequest = {index, slot.Generation};
        return m_LatestRequest;
    }

    void CutscenePlaybackRegistry::Cancel(CutscenePlaybackHandle handle)
    {
        if (IsValid(handle) && m_Slots[handle.Slot].State == CutscenePlaybackState::Pending)
        {
            EndPlayback(handle, CutsceneEndReason::Aborted);
        }
    }

    void CutscenePlaybackRegistry::AbortPendingRequests()
    {
        for (uint32_t i = 0; i < m_UsedSlots; ++i)
        {
            Cancel({i, m_Slots[i].Generation});
        }
    }

    void CutscenePlaybackRegistry::AbortPendingRequestsExceptLatest()
    {
        for (uint32_t i = 0; i < m_UsedSlots; ++i)
        {
            const CutscenePlaybackHandle handle{i, m_Slots[i].Generation};
            if (handle != m_LatestRequest)
            {
                Cancel(handle);
            }
        }
    }

    void CutscenePlaybackRegistry::MarkPendingRequests()
    {
        for (uint32_t i = 0; i < m_UsedSlots; ++i)
        {
            auto& slot = m_Slots[i];
            slot.bMarkedBeforeTransition = slot.State == CutscenePlaybackState::Pending;
        }
    }

    void CutscenePlaybackRegistry::AbortMarkedPendingRequests()
    {
        for (uint32_t i = 0; i < m_UsedSlots; ++i)
        {
            auto& slot = m_Slots[i];
            if (slot.bMarkedBeforeTransition && slot.State == CutscenePlaybackState::Pending)
            {
                Cancel({i, slot.Generation});
            }
            slot.bMarkedBeforeTransition = false;
        }
    }

    CutscenePlaybackHandle CutscenePlaybackRegistry::BeginPlayback(CutscenePlaybackHandle request, const Core::Identity& cutsceneId,
                                                                   CutscenePlayer* player)
    {
        if (!IsValid(request))
        {
            return {};
        }

        auto& slot = m_Slots[request.Slot];
        if (slot.State != CutscenePlaybackState::Pending || slot.CutsceneId != cutsceneId)
        {
            return {};
        }

        slot.State = CutscenePlaybackState::Playing;
        slot.Player = player;
        return request;
    }

    void CutscenePlaybackRegistry::SetModeSuspended(CutscenePlaybackHandle handle, bool bSuspended)
    {
        auto* slot = FindPlayingSlot(handle);
        if (!slot)
        {
            return;
        }

        slot->bModeSuspended = bSuspended;
        if (!bSuspended && slot->bSkipPending)
        {
            slot->bSkipPending = false;
            slot->Player->Skip();
        }
    }

    void CutscenePlaybackRegistry::EndPlayback(CutscenePlaybackHandle handle, CutsceneEndReason reason)
    {
        if (!IsValid(handle) || m_Slots[handle.Slot].State == CutscenePlaybackState::Ended)
        {
            return;
        }

        auto& slot = m_Slots[handle.Slot];
        slot.State = CutscenePlaybackState::Ended;
        slot.Order = m_NextOrder++;
        slot.EndReason = reason;
        slot.Player = nullptr;
        slot.bModeSuspended = false;
        slot.bSkipPending = false;
    }

    CutscenePlaybackState CutscenePlaybackRegistry::PlaybackSlot::GetCurrentState() const
    {
        if (State == CutscenePlaybackState::Playing && Player && Player->IsEnded())
        {
            return CutscenePlaybackState::Ended;
        }
        return State;
    }

    bool CutscenePlaybackRegistry::IsValid(CutscenePlaybackHandle handle) const
    {
        return handle.Slot < m_UsedSlots && m_Slots[handle.Slot].Generation == handle.Generation;
    }

    CutscenePlaybackRegistry::PlaybackSlot* CutscenePlaybackRegistry::FindPlayingSlot(CutscenePlaybackHandle handle)
    {
        if (!IsValid(handle))
        {
            return nullptr;
        }
        auto& slot = m_Slots[handle.Slot];
        return slot.GetCurrentState() == CutscenePlaybackState::Playing && slot.Player ? &slot : nullptr;
    }

    bool CutscenePlaybackRegistry::IsPlaying(CutscenePlaybackHandle handle) const
    {
        return IsValid(handle) && m_Slots[handle.Slot].GetCurrentState() != CutscenePlaybackState::Ended;
    }

    bool CutscenePlaybackRegistry::IsFinished(CutscenePlaybackHandle handle) const
    {
        return IsValid(handle) && m_Slots[handle.Slot].GetCurrentState() == CutscenePlaybackState::Ended;
    }

    bool CutscenePlaybackRegistry::Skip(CutscenePlaybackHandle handle)
    {
        auto* slot = FindPlayingSlot(handle);
        if (!slot)
        {
            return false;
        }
        if (slot->bModeSuspended)
        {
            // 上のモードがアクターを返すまで、何度要求されても 1 回分だけ保留する。
            slot->bSkipPending = true;
            return true;
        }
        return slot->Player->Skip();
    }

    bool CutscenePlaybackRegistry::TryGetEndReason(CutscenePlaybackHandle handle, CutsceneEndReason& outReason) const
    {
        if (!IsFinished(handle))
        {
            return false;
        }
        const auto& slot = m_Slots[handle.Slot];
        outReason = slot.State == CutscenePlaybackState::Ended ? slot.EndReason : GetEndReason(slot.Player->GetState());
        return true;
    }

    void CutscenePlaybackRegistry::Reset()
    {
        for (auto& slot : m_Slots)
        {
            const uint32_t generation = NextGeneration(slot.Generation);
            slot = {};
            slot.Generation = generation;
        }
        m_LatestRequest = {};
        m_UsedSlots = 0;
        m_NextOrder = 0;
        m_GameModeId = {};
    }
} // namespace NorvesLib::Modules::Cinematic
