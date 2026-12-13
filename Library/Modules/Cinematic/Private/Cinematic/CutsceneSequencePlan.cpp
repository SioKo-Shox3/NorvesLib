// フレーム番号から整数で時刻を求め、隣り合うフレームのカメラを比べてカットの位置を記録する。
#include "Cinematic/CutsceneSequencePlan.h"

#include "Cinematic/TimelineEvaluator.h"

#include <algorithm>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        // CutsceneFrameWriter::Write が連続再生中に行うカットと、時間 0 のショットの追加・解放を数える。
        bool IsCameraCut(const Timeline& timeline, const EvaluatedCamera& previous, const EvaluatedCamera& current)
        {
            if (!current.bActive)
            {
                // 通常再生でショットが途切れると、ブレンドせずに解放する。
                return previous.bActive;
            }
            if (!previous.bActive)
            {
                // ゲームカメラからのブレンド中だけ、ショットの追加に時間をかける。
                if (current.BlendFromShotIndex < 0 && current.BlendWeight < 1.0f)
                {
                    const auto& shot = timeline.Tracks[current.TrackIndex].Camera.Shots[current.ShotIndex];
                    return shot.BlendIn.Duration <= 0;
                }
                return true;
            }

            const bool bSameTrack = current.TrackIndex == previous.TrackIndex;
            const bool bChangedShot = !bSameTrack || current.ShotIndex != previous.ShotIndex;
            const bool bBlendsFromLast = bSameTrack && current.BlendFromShotIndex == previous.ShotIndex && current.BlendWeight < 1.0f;
            return bChangedShot && !bBlendsFromLast;
        }
    }

    bool CutsceneSequencePlan::TryCreate(const Timeline& timeline, uint32_t frameRate, CutsceneSequencePlan& outPlan,
                                         Core::Container::String* outError)
    {
        const uint32_t fps = frameRate == 0 ? timeline.FrameRate : frameRate;
        if (fps == 0 || TimelineTicksPerSecond % fps != 0)
        {
            if (outError)
            {
                *outError = TEXT("フレームレートには 48000 を割り切る正の整数を指定してください。");
            }
            return false;
        }
        if (timeline.Duration < 0)
        {
            if (outError)
            {
                *outError = TEXT("タイムラインの長さは 0 tick 以上にしてください。");
            }
            return false;
        }

        if (outError)
        {
            outError->clear();
        }
        outPlan.m_FrameRate = fps;
        outPlan.m_TicksPerFrame = TimelineTicksPerSecond / fps;
        outPlan.m_Duration = timeline.Duration;
        // 終端の直前の tick が属するフレームまでを数え、切り上げの加算による桁あふれを避ける。
        outPlan.m_FrameCount = timeline.Duration == 0 ? 0 : (timeline.Duration - 1) / outPlan.m_TicksPerFrame + 1;
        outPlan.m_CutFrames.clear();

        EvaluatedFrame frames[2];
        for (int64_t frame = 0; frame < outPlan.m_FrameCount; ++frame)
        {
            auto& current = frames[frame % 2];
            TimelineEvaluator::Evaluate(timeline, outPlan.GetPlayerTick(frame), current);
            if (frame > 0 && IsCameraCut(timeline, frames[(frame - 1) % 2].Camera, current.Camera))
            {
                outPlan.m_CutFrames.push_back(frame);
            }
        }
        return true;
    }

    TimelineTick CutsceneSequencePlan::GetPlayerTick(int64_t frame) const
    {
        if (frame < 0)
        {
            return 0;
        }
        return frame >= m_FrameCount ? m_Duration : GetFrameTick(frame);
    }

    bool CutsceneSequencePlan::TrySliceRange(int64_t first, int64_t last, CutsceneSequenceRange& outRange) const
    {
        if (first < 0 || last < first || last >= m_FrameCount)
        {
            return false;
        }
        outRange = {first, last};
        return true;
    }

    bool CutsceneSequencePlan::IsCutFrame(int64_t frame) const
    {
        return std::binary_search(m_CutFrames.begin(), m_CutFrames.end(), frame);
    }

    void CutsceneSequencePlan::CollectCutFrames(const CutsceneSequenceRange& range,
                                                Core::Container::VariableArray<int64_t>& outFrames) const
    {
        outFrames.clear();
        auto it = std::lower_bound(m_CutFrames.begin(), m_CutFrames.end(), range.First);
        for (; it != m_CutFrames.end() && *it <= range.Last; ++it)
        {
            outFrames.push_back(*it);
        }
    }
}
