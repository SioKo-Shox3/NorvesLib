// 再生要求を受け付けた順にプレイヤーと結び、終了した順に枠を再利用する。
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
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_PLAYBACK stage=request_full limit=%u 全枠が開始待ちか再生中のため、再生を要求できません。", MaxSlots);
                return {};
            }
            m_Slots[index].Generation = NextGeneration(m_Slots[index].Generation);
        }

        auto& slot = m_Slots[index];
        slot.CutsceneId = cutsceneId;
        slot.State = CutscenePlaybackState::Pending;
        slot.Order = m_NextOrder++;
        return {index, slot.Generation};
    }

    void CutscenePlaybackRegistry::Cancel(CutscenePlaybackHandle handle)
    {
        if (Matches(handle) && m_Slots[handle.Slot].State == CutscenePlaybackState::Pending)
        {
            EndPlayback(handle, CutsceneEndReason::Aborted);
        }
    }

    CutscenePlaybackHandle CutscenePlaybackRegistry::BeginPlayback(const Core::Identity& cutsceneId, CutscenePlayer* player)
    {
        uint32_t index = MaxSlots;
        for (uint32_t i = 0; i < m_UsedSlots; ++i)
        {
            const auto& slot = m_Slots[i];
            if (slot.State == CutscenePlaybackState::Pending && slot.CutsceneId == cutsceneId &&
                (index == MaxSlots || slot.Order < m_Slots[index].Order))
            {
                index = i;
            }
        }
        if (index == MaxSlots)
        {
            return {};
        }

        auto& slot = m_Slots[index];
        slot.State = CutscenePlaybackState::Playing;
        slot.Player = player;
        return {index, slot.Generation};
    }

    void CutscenePlaybackRegistry::EndPlayback(CutscenePlaybackHandle handle, CutsceneEndReason reason)
    {
        if (!IsPlaying(handle))
        {
            return;
        }

        auto& slot = m_Slots[handle.Slot];
        slot.State = CutscenePlaybackState::Ended;
        slot.Order = m_NextOrder++;
        slot.EndReason = reason;
        slot.Player = nullptr;
    }

    bool CutscenePlaybackRegistry::Matches(CutscenePlaybackHandle handle) const
    {
        return handle.Slot < m_UsedSlots && m_Slots[handle.Slot].Generation == handle.Generation;
    }

    bool CutscenePlaybackRegistry::IsPlaying(CutscenePlaybackHandle handle) const
    {
        return Matches(handle) && m_Slots[handle.Slot].State != CutscenePlaybackState::Ended;
    }

    bool CutscenePlaybackRegistry::IsFinished(CutscenePlaybackHandle handle) const
    {
        return Matches(handle) && m_Slots[handle.Slot].State == CutscenePlaybackState::Ended;
    }

    bool CutscenePlaybackRegistry::Skip(CutscenePlaybackHandle handle)
    {
        if (!Matches(handle))
        {
            return false;
        }
        const auto& slot = m_Slots[handle.Slot];
        return slot.State == CutscenePlaybackState::Playing && slot.Player && slot.Player->Skip();
    }

    bool CutscenePlaybackRegistry::TryGetEndReason(CutscenePlaybackHandle handle, CutsceneEndReason& outReason) const
    {
        if (!IsFinished(handle))
        {
            return false;
        }
        outReason = m_Slots[handle.Slot].EndReason;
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
        m_UsedSlots = 0;
        m_NextOrder = 0;
        m_GameModeId = {};
    }
} // namespace NorvesLib::Modules::Cinematic
