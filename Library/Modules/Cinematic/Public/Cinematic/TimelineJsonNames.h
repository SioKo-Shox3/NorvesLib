// タイムラインの列挙値と JSON に保存する綴りを相互変換する。
#pragma once

#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace TimelineJsonNameDetail
    {
        template <typename Enum>
        struct Entry
        {
            Enum Value;
            const char* Name;
        };

        template <typename Enum, size_t N>
        inline const char* FindName(const Entry<Enum> (&entries)[N], Enum value)
        {
            for (const auto& entry : entries)
            {
                if (entry.Value == value)
                    return entry.Name;
            }
            return "";
        }

        template <typename Enum, size_t N>
        inline bool TryParse(const Entry<Enum> (&entries)[N], const Container::String& text, Enum& outValue)
        {
            for (const auto& entry : entries)
            {
                if (text == entry.Name)
                {
                    outValue = entry.Value;
                    return true;
                }
            }
            return false;
        }

        inline constexpr Entry<TimelineTrackKind> TrackKindNames[] = {
            {TimelineTrackKind::Camera, "camera"},
            {TimelineTrackKind::Transform, "transform"},
            {TimelineTrackKind::Visibility, "visibility"},
            {TimelineTrackKind::Animation, "animation"},
            {TimelineTrackKind::Env, "env"},
            {TimelineTrackKind::Post, "post"},
            {TimelineTrackKind::Audio, "audio"},
            {TimelineTrackKind::Subtitle, "subtitle"},
            {TimelineTrackKind::Event, "event"},
            {TimelineTrackKind::Control, "control"},
            {TimelineTrackKind::Lifecycle, "lifecycle"},
            {TimelineTrackKind::VideoClip, "videoClip"},
        };

        inline constexpr Entry<TimelineInterp> InterpNames[] = {
            {TimelineInterp::Step, "step"},
            {TimelineInterp::Linear, "linear"},
            {TimelineInterp::Bezier, "bezier"},
            {TimelineInterp::CatmullRom, "catmull"},
            {TimelineInterp::Ease, "ease"},
        };

        inline constexpr Entry<TimelineEase> EaseNames[] = {
            {TimelineEase::Linear, "linear"},
            {TimelineEase::InQuad, "easeInQuad"},
            {TimelineEase::OutQuad, "easeOutQuad"},
            {TimelineEase::InOutQuad, "easeInOutQuad"},
            {TimelineEase::InCubic, "easeInCubic"},
            {TimelineEase::OutCubic, "easeOutCubic"},
            {TimelineEase::InOutCubic, "easeInOutCubic"},
            {TimelineEase::InSine, "easeInSine"},
            {TimelineEase::OutSine, "easeOutSine"},
            {TimelineEase::InOutSine, "easeInOutSine"},
            {TimelineEase::SmoothStep, "smoothStep"},
        };

        inline constexpr Entry<BlendCurve> BlendCurveNames[] = {
            {BlendCurve::Linear, "linear"},
            {BlendCurve::EaseIn, "easeIn"},
            {BlendCurve::EaseOut, "easeOut"},
            {BlendCurve::EaseInOut, "easeInOut"},
        };

        inline constexpr Entry<TimelineShotBlendMode> ShotBlendModeNames[] = {
            {TimelineShotBlendMode::Cut, "cut"},
            {TimelineShotBlendMode::Blend, "blend"},
        };

        inline constexpr Entry<TimelineFocusMode> FocusModeNames[] = {
            {TimelineFocusMode::None, "none"},
            {TimelineFocusMode::Actor, "actor"},
            {TimelineFocusMode::Point, "point"},
            {TimelineFocusMode::Keys, "keys"},
        };

        inline constexpr Entry<TimelineActorSource> ActorSourceNames[] = {
            {TimelineActorSource::Host, "host"},
            {TimelineActorSource::Spawn, "spawn"},
        };

        inline constexpr Entry<TimelineActorOnEnd> ActorOnEndNames[] = {
            {TimelineActorOnEnd::Keep, "keep"},
            {TimelineActorOnEnd::Restore, "restore"},
            {TimelineActorOnEnd::Hide, "hide"},
            {TimelineActorOnEnd::Destroy, "destroy"},
        };

        inline constexpr Entry<TimelineSpace> SpaceNames[] = {
            {TimelineSpace::World, "world"},
            {TimelineSpace::Parent, "parent"},
        };

        inline constexpr Entry<TimelineOnSkip> OnSkipNames[] = {
            {TimelineOnSkip::Run, "run"},
            {TimelineOnSkip::Drop, "drop"},
        };

        inline constexpr Entry<TimelineControlOpKind> ControlOpKindNames[] = {
            {TimelineControlOpKind::Branch, "branch"},
            {TimelineControlOpKind::Jump, "jump"},
        };

        inline constexpr Entry<TimelineLifecycleAction> LifecycleActionNames[] = {
            {TimelineLifecycleAction::Spawn, "spawn"},
            {TimelineLifecycleAction::Despawn, "despawn"},
        };
    }

    // 列挙の範囲外は空文字列を返す。未知の綴りは outValue を保って false を返す。
    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineTrackKind value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::TrackKindNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineTrackKind& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::TrackKindNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineInterp value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::InterpNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineInterp& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::InterpNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineEase value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::EaseNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineEase& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::EaseNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(BlendCurve value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::BlendCurveNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, BlendCurve& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::BlendCurveNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineShotBlendMode value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::ShotBlendModeNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineShotBlendMode& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::ShotBlendModeNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineFocusMode value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::FocusModeNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineFocusMode& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::FocusModeNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineActorSource value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::ActorSourceNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineActorSource& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::ActorSourceNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineActorOnEnd value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::ActorOnEndNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineActorOnEnd& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::ActorOnEndNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineSpace value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::SpaceNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineSpace& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::SpaceNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineOnSkip value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::OnSkipNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineOnSkip& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::OnSkipNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineControlOpKind value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::ControlOpKindNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineControlOpKind& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::ControlOpKindNames, text, outValue);
    }

    [[nodiscard]] inline const char* ToTimelineJsonName(TimelineLifecycleAction value)
    {
        return TimelineJsonNameDetail::FindName(TimelineJsonNameDetail::LifecycleActionNames, value);
    }

    [[nodiscard]] inline bool TryParseTimelineJsonName(const Container::String& text, TimelineLifecycleAction& outValue)
    {
        return TimelineJsonNameDetail::TryParse(TimelineJsonNameDetail::LifecycleActionNames, text, outValue);
    }
}
