// タイムラインのトラックの追加・削除、クリップ範囲の変更とマーカーの追加を実装する。
#include "Cinematic/TimelineEditModelInternal.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    bool TimelineEditModel::AddTrack(TimelineTrackKind kind, const Container::String& name, const Container::String& actor)
    {
        if (static_cast<uint8_t>(kind) >= static_cast<uint8_t>(TimelineTrackKind::VideoClip))
        {
            return false;
        }

        const bool bNeedsActor = kind == TimelineTrackKind::Transform || kind == TimelineTrackKind::Visibility ||
                                 kind == TimelineTrackKind::Animation;
        if (bNeedsActor ? (actor.empty() || m_Timeline.FindActorIndex(actor) < 0) : !actor.empty())
        {
            return false;
        }

        Timeline edited = m_Timeline;
        auto& track = edited.Tracks.emplace_back();
        track.Kind = kind;
        track.Name = name;
        switch (kind)
        {
        case TimelineTrackKind::Camera:
        {
            auto& shot = track.Camera.Shots.emplace_back();
            shot.Start = 0;
            shot.End = edited.Duration;
            TimelineEditInternal::UpsertKey(shot.Position, TimelineKey<Math::Vector3>{0, Math::Vector3{0, 0, 0}});
            TimelineEditInternal::UpsertKey(shot.Rotation, TimelineKey<Math::Quaternion>{0, Math::Quaternion::Identity});
            break;
        }
        case TimelineTrackKind::Transform:
            track.Transform.Actor = actor;
            break;
        case TimelineTrackKind::Visibility:
            track.Visibility.Actor = actor;
            break;
        case TimelineTrackKind::Animation:
            track.Animation.Actor = actor;
            break;
        default:
            break;
        }
        return CommitEdit(std::move(edited));
    }

    bool TimelineEditModel::RemoveTrack(int32_t trackIndex)
    {
        if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= m_Timeline.Tracks.size())
        {
            return false;
        }

        Timeline edited = m_Timeline;
        edited.Tracks.erase(edited.Tracks.begin() + trackIndex);

        // 確定時の選択検査が削除後のトラックを参照するよう、後続の添字を先に詰める。
        Container::VariableArray<TimelineKeyRef> selection;
        selection.reserve(m_Selection.size());
        for (auto key : m_Selection)
        {
            if (key.Channel.TrackIndex == trackIndex)
            {
                continue;
            }
            if (key.Channel.TrackIndex > trackIndex)
            {
                --key.Channel.TrackIndex;
            }
            selection.push_back(key);
        }
        auto previousSelection = std::move(m_Selection);
        m_Selection = std::move(selection);
        if (!CommitEdit(std::move(edited)))
        {
            m_Selection = std::move(previousSelection);
            return false;
        }
        return true;
    }

    bool TimelineEditModel::SetClipRange(int32_t trackIndex, int32_t clipIndex, float clipStartSeconds,
                                         float clipEndSeconds, float rate)
    {
        if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= m_Timeline.Tracks.size())
        {
            return false;
        }
        const auto& track = m_Timeline.Tracks[trackIndex];
        if (track.Kind != TimelineTrackKind::Animation ||
            clipIndex < 0 || static_cast<size_t>(clipIndex) >= track.Animation.Clips.size())
        {
            return false;
        }
        if (!std::isfinite(clipStartSeconds) || !std::isfinite(clipEndSeconds) || !std::isfinite(rate) ||
            rate <= 0.0f || clipStartSeconds < 0.0f || (clipEndSeconds != 0.0f && clipEndSeconds <= clipStartSeconds))
        {
            return false;
        }
        const auto& current = track.Animation.Clips[clipIndex];
        if (current.ClipStartSeconds == clipStartSeconds && current.ClipEndSeconds == clipEndSeconds && current.Rate == rate)
        {
            return false;
        }

        Timeline edited = m_Timeline;
        auto& clip = edited.Tracks[trackIndex].Animation.Clips[clipIndex];
        clip.ClipStartSeconds = clipStartSeconds;
        clip.ClipEndSeconds = clipEndSeconds;
        clip.Rate = rate;
        return CommitEdit(std::move(edited));
    }

    bool TimelineEditModel::AddMarker(const Container::String& name, TimelineTick tick)
    {
        if (name.empty() || name.find('\0') != Container::String::npos || !IsTimelineTickInRange(tick))
        {
            return false;
        }
        const TimelineTick snapped = SnapTick(tick);
        if (snapped < 0 || !IsTimelineTickInRange(snapped))
        {
            return false;
        }
        TimelineTick existingTick;
        if (m_Timeline.TryFindLabelTick(name, existingTick))
        {
            return false;
        }

        Timeline edited = m_Timeline;
        edited.Labels.push_back({name, snapped});
        return CommitEdit(std::move(edited));
    }
}
