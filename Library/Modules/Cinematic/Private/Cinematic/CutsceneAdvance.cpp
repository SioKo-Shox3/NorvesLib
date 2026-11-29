// カットシーンの区間内にある項目を順に処理し、ジャンプしたら飛び先から再開する。
#include "Cinematic/CutsceneAdvance.h"
#include "Cinematic/ActorBinding.h"
#include "Cinematic/TimelineEvaluator.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <limits>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        // 最大 tick の次は半開区間の上端で表せない。終端の項目だけをトラック順、項目順に補う。
        void AppendMaxTickEvents(const Timeline& timeline, Container::VariableArray<TimelineEventRef>& refs)
        {
            constexpr auto maxTick = std::numeric_limits<TimelineTick>::max();
            for (size_t i = 0; i < timeline.Tracks.size(); ++i)
            {
                const auto& track = timeline.Tracks[i];
                const auto append = [&](const auto& items)
                {
                    for (size_t j = 0; j < items.size(); ++j)
                    {
                        if (items[j].Tick == maxTick)
                        {
                            refs.push_back({maxTick, static_cast<uint32_t>(i), static_cast<uint32_t>(j), track.Kind});
                        }
                    }
                };
                switch (track.Kind)
                {
                case TimelineTrackKind::Event:     append(track.Event.Events); break;
                case TimelineTrackKind::Audio:     append(track.Audio.Cues); break;
                case TimelineTrackKind::Lifecycle: append(track.Lifecycle.Keys); break;
                case TimelineTrackKind::Control:   append(track.Control.Ops); break;
                default: break;
                }
            }
        }
    }

    bool ResolveCutsceneControlOp(const Timeline& timeline, const TimelineControlOp& op, const ICutsceneHost& host,
                                  ICutsceneBranchResolver* resolver, TimelineTick& outTargetTick)
    {
        const auto findLabel = [&](const Container::String& label)
        {
            if (timeline.TryFindLabelTick(label, outTargetTick))
            {
                return true;
            }
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_CONTROL missing_label=%s 飛び先のラベルが見つかりません。", label.c_str());
            return false;
        };

        if (op.Op == TimelineControlOpKind::Jump)
        {
            return findLabel(op.Label);
        }
        Container::String value;
        if ((resolver && resolver->TryResolveBranch(op, value)) || host.TryReadStateKey(op.Key, value))
        {
            for (const auto& target : op.Targets)
            {
                if (target.Value == value)
                {
                    return findLabel(target.Label);
                }
            }
        }
        return !op.DefaultLabel.empty() && findLabel(op.DefaultLabel);
    }

    CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                          CutsceneAdvanceMode mode, ICutsceneHost& host,
                                          ICutsceneBranchResolver* resolver, const ActorBinding& actors)
    {
        const TimelineTick end = std::max(timeline.Duration, TimelineTick{0});
        position = std::clamp(position, TimelineTick{0}, end);
        CutsceneAdvanceResult result{position};
        const bool skipping = mode == CutsceneAdvanceMode::Skip;
        if (!skipping && budgetTicks <= 0)
        {
            return result;
        }

        int64_t remaining = budgetTicks;
        uint32_t jumps = 0;
        Container::VariableArray<TimelineEventRef> refs;
        for (;;)
        {
            const bool reachEnd = skipping || remaining >= end - position;
            const TimelineTick target = reachEnd ? end : position + remaining;
            const bool includeMaxTick = reachEnd && end == std::numeric_limits<TimelineTick>::max();
            const TimelineTick upper = reachEnd && !includeMaxTick ? end + 1 : target;
            TimelineEvaluator::CollectEvents(timeline, position, upper, refs);
            if (includeMaxTick)
            {
                AppendMaxTickEvents(timeline, refs);
            }

            bool jumped = false;
            for (const auto& ref : refs)
            {
                const auto& track = timeline.Tracks[ref.TrackIndex];
                const CutsceneDispatchContext context{ref.Tick, skipping};
                switch (ref.Kind)
                {
                case TimelineTrackKind::Event:
                {
                    const auto& event = track.Event.Events[ref.ItemIndex];
                    if (!skipping || event.OnSkip == TimelineOnSkip::Run)
                    {
                        host.DispatchEvent(event, context);
                    }
                    break;
                }
                case TimelineTrackKind::Audio:
                {
                    const auto& cue = track.Audio.Cues[ref.ItemIndex];
                    if (!skipping || cue.OnSkip == TimelineOnSkip::Run)
                    {
                        host.PlayAudioCue(cue, context);
                    }
                    break;
                }
                case TimelineTrackKind::Lifecycle:
                {
                    const auto& key = track.Lifecycle.Keys[ref.ItemIndex];
                    const auto handle = actors.GetUsableHandle(timeline.FindActorIndex(key.Actor));
                    if (handle.IsValid())
                    {
                        host.ApplyLifecycle(handle, key.Action, context);
                    }
                    break;
                }
                case TimelineTrackKind::Control:
                {
                    TimelineTick destination = 0;
                    if (ResolveCutsceneControlOp(timeline, track.Control.Ops[ref.ItemIndex], host, resolver, destination))
                    {
                        if (!skipping)
                        {
                            remaining -= ref.Tick - position;
                        }
                        position = std::clamp(destination, TimelineTick{0}, end);
                        result.bJumped = true;
                        jumped = true;
                        if (++jumps > CutsceneMaxJumpsPerAdvance)
                        {
                            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_CONTROL jump_limit=%u ジャンプ回数の上限を超えたため前進を停止しました。", CutsceneMaxJumpsPerAdvance);
                            result.bJumpLimitExceeded = true;
                            result.Position = position;
                            return result;
                        }
                    }
                    break;
                }
                default: break;
                }
                if (jumped)
                {
                    break;
                }
            }
            if (!jumped)
            {
                result.Position = target;
                result.bReachedEnd = reachEnd;
                return result;
            }
        }
    }
}
