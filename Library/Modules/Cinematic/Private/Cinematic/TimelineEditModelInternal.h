// 編集対象チャンネルの解決、キーの検索、型付きの値との相互変換を共有する。
#pragma once

#include "Cinematic/TimelineEditModel.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Cinematic::TimelineEditInternal
{
    /// 読み取りと編集で同じ参照解決を使い、渡された文書の const 性をチャンネルまで保つ。
    template <typename Document, typename F>
    bool VisitChannelImpl(Document& timeline, const TimelineChannelRef& ref, F& visitor)
    {
        if (ref.TrackIndex < 0 || static_cast<size_t>(ref.TrackIndex) >= timeline.Tracks.size())
        {
            return false;
        }
        auto& track = timeline.Tracks[ref.TrackIndex];
        if (track.Kind != GetTimelineChannelTrackKind(ref.Channel))
        {
            return false;
        }
        auto& shots = track.Camera.Shots;
        if (track.Kind == TimelineTrackKind::Camera &&
            (ref.ShotIndex < 0 || static_cast<size_t>(ref.ShotIndex) >= shots.size()))
        {
            return false;
        }

        switch (ref.Channel)
        {
        case TimelineChannelId::CameraPosition:
            visitor(shots[ref.ShotIndex].Position);
            break;
        case TimelineChannelId::CameraRotation:
            visitor(shots[ref.ShotIndex].Rotation);
            break;
        case TimelineChannelId::CameraFocalLengthMm:
            visitor(shots[ref.ShotIndex].FocalLengthMm);
            break;
        case TimelineChannelId::CameraAperture:
            visitor(shots[ref.ShotIndex].Aperture);
            break;
        case TimelineChannelId::CameraExposureEV100:
            visitor(shots[ref.ShotIndex].ExposureEV100);
            break;
        case TimelineChannelId::CameraFocusDistance:
            visitor(shots[ref.ShotIndex].Focus.Distance);
            break;
        case TimelineChannelId::CameraLetterbox:
            visitor(shots[ref.ShotIndex].Letterbox);
            break;
        case TimelineChannelId::CameraFade:
            visitor(shots[ref.ShotIndex].Fade);
            break;
        case TimelineChannelId::TransformPosition:
            visitor(track.Transform.Position);
            break;
        case TimelineChannelId::TransformRotation:
            visitor(track.Transform.Rotation);
            break;
        case TimelineChannelId::VisibilityKeys:
            visitor(track.Visibility.Keys);
            break;
        case TimelineChannelId::EnvSunAltitudeDegrees:
            visitor(track.Env.SunAltitudeDegrees);
            break;
        case TimelineChannelId::EnvSunAzimuthDegrees:
            visitor(track.Env.SunAzimuthDegrees);
            break;
        case TimelineChannelId::EnvFog:
            visitor(track.Env.Fog);
            break;
        case TimelineChannelId::PostExposureCompensation:
            visitor(track.Post.ExposureCompensation);
            break;
        default:
            return false;
        }
        return true;
    }

    /// 有効な参照なら編集用のチャンネルを一度だけ渡す。
    template <typename F>
    bool VisitChannel(Timeline& timeline, const TimelineChannelRef& ref, F&& visitor)
    {
        return VisitChannelImpl(timeline, ref, visitor);
    }

    /// 有効な参照なら読み取り専用のチャンネルを一度だけ渡す。
    template <typename F>
    bool VisitChannel(const Timeline& timeline, const TimelineChannelRef& ref, F&& visitor)
    {
        return VisitChannelImpl(timeline, ref, visitor);
    }

    inline bool ToKeyValue(const float& value, TimelineKeyValue& out)
    {
        out = TimelineKeyValue::FromFloat(value);
        return true;
    }

    inline bool FromKeyValue(const TimelineKeyValue& value, float& out)
    {
        if (value.Type != TimelineKeyValueType::Float)
        {
            return false;
        }
        out = value.Float;
        return true;
    }

    inline bool ToKeyValue(const Math::Vector3& value, TimelineKeyValue& out)
    {
        out = TimelineKeyValue::FromVector3(value);
        return true;
    }

    inline bool FromKeyValue(const TimelineKeyValue& value, Math::Vector3& out)
    {
        if (value.Type != TimelineKeyValueType::Vector3)
        {
            return false;
        }
        out = value.Vector;
        return true;
    }

    inline bool ToKeyValue(const Math::Quaternion& value, TimelineKeyValue& out)
    {
        out = TimelineKeyValue::FromQuaternion(value);
        return true;
    }

    inline bool FromKeyValue(const TimelineKeyValue& value, Math::Quaternion& out)
    {
        if (value.Type != TimelineKeyValueType::Quaternion)
        {
            return false;
        }
        out = value.Rotation;
        return true;
    }

    inline bool ToKeyValue(const bool& value, TimelineKeyValue& out)
    {
        out = TimelineKeyValue::FromBool(value);
        return true;
    }

    inline bool FromKeyValue(const TimelineKeyValue& value, bool& out)
    {
        if (value.Type != TimelineKeyValueType::Bool)
        {
            return false;
        }
        out = value.bBool;
        return true;
    }

    /// 使用する値の全成分が有限かを調べる。
    inline bool IsFiniteKeyValue(const TimelineKeyValue& value)
    {
        switch (value.Type)
        {
        case TimelineKeyValueType::Float:
            return std::isfinite(value.Float);
        case TimelineKeyValueType::Vector3:
            return std::isfinite(value.Vector.x) && std::isfinite(value.Vector.y) && std::isfinite(value.Vector.z);
        case TimelineKeyValueType::Quaternion:
            return std::isfinite(value.Rotation.x) && std::isfinite(value.Rotation.y) &&
                   std::isfinite(value.Rotation.z) && std::isfinite(value.Rotation.w);
        case TimelineKeyValueType::Bool:
            return true;
        }
        return false;
    }

    /// 昇順のキー列から指定 tick の添字を探す。見つからなければ -1。
    template <typename T>
    int32_t FindKeyIndex(const TimelineChannel<T>& channel, TimelineTick tick)
    {
        const auto& keys = channel.Keys;
        const auto it = std::lower_bound(keys.begin(), keys.end(), tick, [](const auto& key, TimelineTick target)
        {
            return key.Tick < target;
        });
        if (it == keys.end() || it->Tick != tick)
        {
            return -1;
        }
        return static_cast<int32_t>(it - keys.begin());
    }
} // namespace NorvesLib::Modules::Cinematic::TimelineEditInternal
