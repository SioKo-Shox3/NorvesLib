// 単一チャンネルの選択キーをコピーし、相対時刻と補間を保って貼り付ける。
#include "Cinematic/TimelineEditModelInternal.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    bool TimelineEditModel::CopySelection()
    {
        if (m_Selection.empty())
        {
            return false;
        }
        const auto& channel = m_Selection.front().Channel;
        Container::VariableArray<TimelineTick> ticks;
        ticks.reserve(m_Selection.size());
        for (const auto& selected : m_Selection)
        {
            if (!(selected.Channel == channel))
            {
                return false;
            }
            ticks.push_back(selected.Tick);
        }

        std::sort(ticks.begin(), ticks.end());
        const TimelineTick first = ticks.front();
        // 外部から渡された文書でも、相対時刻を表せない場合は減算前に拒む。
        if (first < 0 && ticks.back() > (std::numeric_limits<TimelineTick>::max)() + first)
        {
            return false;
        }

        Container::VariableArray<ClipboardKey> copied;
        copied.reserve(ticks.size());
        TimelineEditInternal::VisitChannel(GetTimeline(), channel, [&](const auto& source)
        {
            for (const TimelineTick tick : ticks)
            {
                const auto index = TimelineEditInternal::FindKeyIndex(source, tick);
                if (index < 0)
                {
                    return;
                }
                const auto& key = source.Keys[index];
                TimelineKeyValue value;
                if (!TimelineEditInternal::ToKeyValue(key.Value, value))
                {
                    return;
                }
                copied.push_back({tick - first, value, key.Interp, key.Ease, key.TangentIn, key.TangentOut});
            }
        });
        if (copied.size() != ticks.size())
        {
            return false;
        }

        m_Clipboard = std::move(copied);
        m_ClipboardType = GetTimelineChannelValueType(channel.Channel);
        m_bHasClipboard = true;
        return true;
    }

    bool TimelineEditModel::HasClipboard() const
    {
        return m_bHasClipboard;
    }

    bool TimelineEditModel::Paste(const TimelineChannelRef& channel, TimelineTick tick)
    {
        if (!m_bHasClipboard || !HasChannel(channel) ||
            GetTimelineChannelValueType(channel.Channel) != m_ClipboardType || !IsTimelineTickInRange(tick))
        {
            return false;
        }
        const TimelineTick base = SnapTick(tick);
        // オフセットは 0 から昇順なので、両端を調べれば全キーの貼り先を加算前に検証できる。
        if (base < 0 || !IsTimelineTickInRange(base) || m_Clipboard.back().Offset > TimelineMaxAbsTick - base)
        {
            return false;
        }

        Timeline edited = m_Timeline;
        Container::VariableArray<TimelineKeyRef> pasted;
        pasted.reserve(m_Clipboard.size());
        bool bChanged = false;
        TimelineEditInternal::VisitChannel(edited, channel, [&]<typename T>(TimelineChannel<T>& target)
        {
            for (const auto& copied : m_Clipboard)
            {
                T value{};
                if (!TimelineEditInternal::FromKeyValue(copied.Value, value))
                {
                    return;
                }
                const TimelineTick destination = base + copied.Offset;
                const TimelineKey<T> key{destination, value, copied.Interp, copied.Ease, copied.TangentIn, copied.TangentOut};
                if (TimelineEditInternal::UpsertKey(target, key))
                {
                    bChanged = true;
                }
                pasted.push_back({channel, destination});
            }
        });
        if (!bChanged || pasted.size() != m_Clipboard.size())
        {
            return false;
        }

        TimelineEditInternal::SyncFocusModeWithDistance(edited, channel);
        if (!CommitEdit(std::move(edited)))
        {
            return false;
        }
        m_Selection = std::move(pasted);
        return true;
    }
} // namespace NorvesLib::Modules::Cinematic
