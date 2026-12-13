// 音の出来事の追加、失効、読み手ごとの取り出しを実装する。
#include "Audio/AudioNoiseEvents.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Audio
{
    bool AudioNoiseQueue::Push(const AudioNoiseEvent& event)
    {
        if (!std::isfinite(event.Position.x) || !std::isfinite(event.Position.y) || !std::isfinite(event.Position.z) ||
            !std::isfinite(event.RadiusMeters) || event.RadiusMeters <= 0.0f ||
            !std::isfinite(event.Loudness) || event.Loudness < 0.0f)
        {
            return false;
        }

        Slot& slot = m_Slots[m_NextSequence % kCapacity];
        if (slot.Sequence != UINT64_MAX && m_TimeSeconds - slot.TimeSeconds < kTimeToLiveSeconds)
        {
            ++m_DroppedCount;
        }

        slot.Event = event;
        slot.Event.Frame = m_Frame;
        slot.TimeSeconds = m_TimeSeconds;
        slot.Sequence = m_NextSequence++;
        return true;
    }

    void AudioNoiseQueue::Advance(float deltaSeconds)
    {
        ++m_Frame;
        if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f)
        {
            return;
        }

        if (deltaSeconds >= kTimeToLiveSeconds)
        {
            // 全件が失効するので時刻の原点を移す。大きな経過秒数の後も短い時間差を保てる。
            Clear();
            m_TimeSeconds = 0.0;
            return;
        }
        m_TimeSeconds += deltaSeconds;
    }

    AudioNoiseCursor AudioNoiseQueue::CreateCursor() const
    {
        return {m_NextSequence};
    }

    uint32_t AudioNoiseQueue::Read(AudioNoiseCursor& cursor, Core::Container::Span<AudioNoiseEvent> outEvents) const
    {
        const uint64_t oldest = m_NextSequence - std::min<uint64_t>(m_NextSequence, kCapacity);
        cursor.NextSequence = std::max(cursor.NextSequence, oldest);
        uint32_t written = 0;
        while (cursor.NextSequence < m_NextSequence && written < outEvents.size())
        {
            const uint64_t sequence = cursor.NextSequence++;
            const Slot& slot = m_Slots[sequence % kCapacity];
            if (slot.Sequence == sequence && m_TimeSeconds - slot.TimeSeconds < kTimeToLiveSeconds)
            {
                outEvents[written++] = slot.Event;
            }
        }
        return written;
    }

    uint64_t AudioNoiseQueue::GetDroppedNoiseEventCount() const
    {
        return m_DroppedCount;
    }

    uint64_t AudioNoiseQueue::GetPushedNoiseEventCount() const
    {
        return m_NextSequence;
    }

    uint64_t AudioNoiseQueue::GetFrame() const
    {
        return m_Frame;
    }

    void AudioNoiseQueue::Clear()
    {
        for (Slot& slot : m_Slots)
        {
            slot.Sequence = UINT64_MAX;
        }
    }
} // namespace NorvesLib::Modules::Audio
