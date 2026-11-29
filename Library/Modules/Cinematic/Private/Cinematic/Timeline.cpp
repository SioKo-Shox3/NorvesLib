// タイムラインの秒数変換と、論理名からアクター・ラベルを引く処理を実装する。
// 四つの公開ヘッダーを取り込み、Domain のビルドで宣言とインライン定義の整合を確かめる。
#include "Cinematic/Timeline.h"
#include "Cinematic/TimelineCurves.h"
#include "Cinematic/TimelineJson.h"
#include "Cinematic/TimelineJsonNames.h"
#include <cmath>

namespace NorvesLib::Modules::Cinematic
{
    TimelineTick TimelineSecondsToTicks(double seconds)
    {
        if (!std::isfinite(seconds))
            return 0;

        const double ticks = std::round(seconds * TimelineTicksPerSecond);
        // 2^63 は double で正確に表せる。整数へ変換する前に両端を処理する。
        constexpr double upperBound = -static_cast<double>(INT64_MIN);
        if (ticks >= upperBound)
            return INT64_MAX;
        if (ticks <= -upperBound)
            return INT64_MIN;
        return static_cast<TimelineTick>(ticks);
    }

    TimelineTick DeriveTimelineAnimationClipEnd(const TimelineAnimationClip& clip, TimelineTick timelineDuration)
    {
        const double startSeconds = clip.ClipStartSeconds;
        const double endSeconds = clip.ClipEndSeconds;
        const double rate = clip.Rate;
        if (clip.bLoop || !std::isfinite(startSeconds) || !std::isfinite(endSeconds) || !std::isfinite(rate) ||
            endSeconds <= startSeconds || rate <= 0.0)
            return clip.Start > timelineDuration ? clip.Start : timelineDuration;

        const TimelineTick length = TimelineSecondsToTicks((endSeconds - startSeconds) / rate);
        return clip.Start > INT64_MAX - length ? INT64_MAX : clip.Start + length;
    }

    int32_t Timeline::FindActorIndex(const Container::String& name) const
    {
        for (size_t i = 0; i < Actors.size(); ++i)
        {
            if (Actors[i].Name == name)
                return static_cast<int32_t>(i);
        }
        return -1;
    }

    int32_t Timeline::FindLabelIndex(const Container::String& name) const
    {
        for (size_t i = 0; i < Labels.size(); ++i)
        {
            if (Labels[i].Name == name)
                return static_cast<int32_t>(i);
        }
        return -1;
    }

    bool Timeline::TryFindLabelTick(const Container::String& name, TimelineTick& outTick) const
    {
        const auto findTick = [&](const Container::VariableArray<TimelineLabel>& labels)
        {
            for (const auto& label : labels)
            {
                if (label.Name == name)
                {
                    outTick = label.Tick;
                    return true;
                }
            }
            return false;
        };

        if (findTick(Labels))
            return true;
        for (const auto& track : Tracks)
        {
            if (track.Kind == TimelineTrackKind::Control && findTick(track.Control.Labels))
                return true;
        }
        return false;
    }
}
