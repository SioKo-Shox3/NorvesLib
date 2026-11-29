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
}
