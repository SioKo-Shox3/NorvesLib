// タイムラインのキーの追加、移動、削除と補間・値の変更を実装する。
#include "Cinematic/TimelineEditModelInternal.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using namespace TimelineEditInternal;

        template <typename T>
        bool WriteKeyValue(TimelineChannel<T>& channel, const TimelineKeyRef& ref, const TimelineKeyValue& value, bool bAllowInsert)
        {
            T typedValue{};
            if (!FromKeyValue(value, typedValue))
            {
                return false;
            }

            const auto index = FindKeyIndex(channel, ref.Tick);
            if (index >= 0)
            {
                auto& existing = channel.Keys[index];
                if (AreKeyValuesEqual(existing.Value, typedValue))
                {
                    return false;
                }
                existing.Value = typedValue;
                return true;
            }

            if (!bAllowInsert)
            {
                return false;
            }
            TimelineKey<T> key{ref.Tick, typedValue};
            if (GetTimelineChannelTrackKind(ref.Channel.Channel) == TimelineTrackKind::Env)
            {
                key.Interp = TimelineInterp::Step;
            }
            return UpsertKey(channel, key);
        }

        /// 整列用の一時領域には添字を置き、整列後に値や接線を含めてキーを移す。
        template <typename T>
        bool SortMovedKeys(TimelineChannel<T>& channel)
        {
            auto& keys = channel.Keys;
            Container::VariableArray<size_t> order(keys.size());
            for (size_t i = 0; i < order.size(); ++i)
            {
                order[i] = i;
            }
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b)
            {
                return keys[a].Tick < keys[b].Tick;
            });

            Container::VariableArray<TimelineKey<T>> sorted;
            sorted.reserve(keys.size());
            for (const auto index : order)
            {
                if (!sorted.empty() && sorted.back().Tick == keys[index].Tick)
                {
                    return false;
                }
                sorted.push_back(std::move(keys[index]));
            }
            keys = std::move(sorted);
            return true;
        }

        template <typename F>
        bool VisitExistingKey(Timeline& edited, const TimelineKeyRef& ref, F visitor)
        {
            bool bFound = false;
            VisitChannel(edited, ref.Channel, [&](auto& channel)
            {
                const auto index = FindKeyIndex(channel, ref.Tick);
                if (index >= 0)
                {
                    bFound = true;
                    visitor(channel, index);
                }
            });
            return bFound;
        }
    }

    bool TimelineEditModel::AddKey(const TimelineChannelRef& channel, TimelineTick tick, const TimelineKeyValue& value)
    {
        if (!HasChannel(channel) || value.Type != GetTimelineChannelValueType(channel.Channel) ||
            !TimelineEditInternal::IsUsableKeyValue(value) || !IsTimelineTickInRange(tick))
        {
            return false;
        }
        const TimelineTick snapped = SnapTick(tick);
        if (snapped < 0 || !IsTimelineTickInRange(snapped))
        {
            return false;
        }

        Timeline edited = m_Timeline;
        bool bChanged = false;
        TimelineEditInternal::VisitChannel(edited, channel, [&](auto& target)
        {
            bChanged = WriteKeyValue(target, {channel, snapped}, value, true);
        });
        if (!bChanged)
        {
            return false;
        }
        TimelineEditInternal::SyncFocusModeWithDistance(edited, channel);
        return CommitEdit(std::move(edited));
    }

    bool TimelineEditModel::MoveKeys(TimelineTick deltaTicks)
    {
        if (m_Selection.empty() || deltaTicks < -2 * TimelineMaxAbsTick || deltaTicks > 2 * TimelineMaxAbsTick)
        {
            return false;
        }

        // 外部から渡された文書でも加算があふれないよう、丸めで範囲に入り得る元時刻だけを扱う。
        const TimelineTick step = GetTicksPerFrame();
        const TimelineTick minSourceTick = -step - deltaTicks;
        const TimelineTick maxSourceTick = TimelineMaxAbsTick + step - deltaTicks;
        Timeline edited = m_Timeline;
        auto movedSelection = m_Selection;
        Container::VariableArray<TimelineChannelRef> movedChannels;
        for (auto& selected : movedSelection)
        {
            if (selected.Tick < minSourceTick || selected.Tick > maxSourceTick)
            {
                return false;
            }
            const TimelineTick destination = SnapTick(selected.Tick + deltaTicks);
            if (destination < 0 || !IsTimelineTickInRange(destination))
            {
                return false;
            }

            // 全キーの移動が済むまで順序を保ち、添字は常に移動前の文書で探す。
            int32_t index = -1;
            TimelineEditInternal::VisitChannel(m_Timeline, selected.Channel, [&](const auto& source)
            {
                index = TimelineEditInternal::FindKeyIndex(source, selected.Tick);
            });
            if (index < 0)
            {
                return false;
            }
            if (destination == selected.Tick)
            {
                continue;
            }
            TimelineEditInternal::VisitChannel(edited, selected.Channel, [&](auto& target)
            {
                target.Keys[index].Tick = destination;
            });
            selected.Tick = destination;
            if (std::find(movedChannels.begin(), movedChannels.end(), selected.Channel) == movedChannels.end())
            {
                movedChannels.push_back(selected.Channel);
            }
        }

        if (movedChannels.empty())
        {
            return false;
        }
        for (const auto& ref : movedChannels)
        {
            bool bSorted = false;
            TimelineEditInternal::VisitChannel(edited, ref, [&](auto& target)
            {
                bSorted = SortMovedKeys(target);
            });
            if (!bSorted)
            {
                return false;
            }
        }

        for (const auto& selected : movedSelection)
        {
            TimelineEditInternal::SyncFocusModeWithDistance(edited, selected.Channel);
        }

        auto previousSelection = std::move(m_Selection);
        m_Selection = std::move(movedSelection);
        if (!CommitEdit(std::move(edited)))
        {
            m_Selection = std::move(previousSelection);
            return false;
        }
        return true;
    }

    bool TimelineEditModel::DeleteKeys()
    {
        if (m_Selection.empty())
        {
            return false;
        }
        Timeline edited = m_Timeline;
        for (const auto& ref : m_Selection)
        {
            const bool bFound = VisitExistingKey(edited, ref, [](auto& target, int32_t index)
            {
                target.Keys.erase(target.Keys.begin() + index);
            });
            if (!bFound)
            {
                return false;
            }
            TimelineEditInternal::SyncFocusModeWithDistance(edited, ref.Channel);
        }
        return CommitEdit(std::move(edited));
    }

    bool TimelineEditModel::SetInterp(TimelineInterp interp, TimelineEase ease)
    {
        if (m_Selection.empty() || static_cast<uint8_t>(interp) > static_cast<uint8_t>(TimelineInterp::Ease) ||
            static_cast<uint8_t>(ease) > static_cast<uint8_t>(TimelineEase::SmoothStep))
        {
            return false;
        }
        Timeline edited = m_Timeline;
        bool bChanged = false;
        for (const auto& ref : m_Selection)
        {
            const bool bFound = VisitExistingKey(edited, ref, [&](auto& target, int32_t index)
            {
                auto& key = target.Keys[index];
                if (key.Interp != interp || key.Ease != ease)
                {
                    key.Interp = interp;
                    key.Ease = ease;
                    bChanged = true;
                }
            });
            if (!bFound)
            {
                return false;
            }
            TimelineEditInternal::SyncFocusModeWithDistance(edited, ref.Channel);
        }
        if (!bChanged)
        {
            return false;
        }
        return CommitEdit(std::move(edited));
    }

    bool TimelineEditModel::SetValue(const TimelineKeyRef& key, const TimelineKeyValue& value)
    {
        if (!HasChannel(key.Channel) || value.Type != GetTimelineChannelValueType(key.Channel.Channel) ||
            !TimelineEditInternal::IsUsableKeyValue(value))
        {
            return false;
        }
        Timeline edited = m_Timeline;
        bool bChanged = false;
        TimelineEditInternal::VisitChannel(edited, key.Channel, [&](auto& target)
        {
            bChanged = WriteKeyValue(target, key, value, false);
        });
        if (!bChanged)
        {
            return false;
        }
        TimelineEditInternal::SyncFocusModeWithDistance(edited, key.Channel);
        return CommitEdit(std::move(edited));
    }
} // namespace NorvesLib::Modules::Cinematic
