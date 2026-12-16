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
        enum VisitMark : uint8_t { Unseen, Processed, JumpTaken };
        using TrackVisitMarks = Container::VariableArray<Container::VariableArray<uint8_t>>;

        uint8_t& GetVisitMark(TrackVisitMarks& marks, size_t trackCount, const TimelineEventRef& ref, size_t itemCount)
        {
            if (marks.empty())
            {
                marks.resize(trackCount);
            }
            auto& trackMarks = marks[ref.TrackIndex];
            if (trackMarks.empty())
            {
                trackMarks.resize(itemCount, Unseen);
            }
            return trackMarks[ref.ItemIndex];
        }

        bool RecordJumpAndCheckLimit(uint8_t& mark, uint32_t& repeatJumps)
        {
            if (mark == JumpTaken)
            {
                return ++repeatJumps > CutsceneMaxJumpsPerAdvance;
            }
            mark = JumpTaken;
            return false;
        }

        bool TryReadOverride(const CutsceneStateOverrides& overrides, const Container::String& key, Container::String& outValue)
        {
            const auto it = overrides.find(key);
            if (it == overrides.end())
            {
                return false;
            }
            outValue = it->second;
            return true;
        }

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
                                  ICutsceneBranchResolver* resolver, const CutsceneStateOverrides* overrides,
                                  TimelineTick& outTargetTick)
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
        bool resolved = resolver && resolver->TryResolveBranch(op, value);
        if (!resolved && overrides)
        {
            resolved = TryReadOverride(*overrides, op.Key, value);
        }
        if (resolved || host.TryReadStateKey(op.Key, value))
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

    bool CollectCutsceneSkipPath(const Timeline& timeline, TimelineTick position, const ICutsceneHost& host,
                                 ICutsceneBranchResolver* resolver, Container::VariableArray<TimelineEventRef>& outItems)
    {
        outItems.clear();
        const TimelineTick end = std::max(timeline.Duration, TimelineTick{0});
        position = std::clamp(position, TimelineTick{0}, end);
        const bool includeMaxTick = end == std::numeric_limits<TimelineTick>::max();
        const TimelineTick upper = includeMaxTick ? end : end + 1;

        TrackVisitMarks marks;
        CutsceneStateOverrides overrides;
        const CutsceneStateLookup readOverride = [&overrides](const Container::String& key, Container::String& outValue)
        {
            return TryReadOverride(overrides, key, outValue);
        };
        // 新しいイベントを集めたら輪の判定だけをやり直し、収集済みの印と再ジャンプの回数は引き継ぐ。
        TrackVisitMarks controlsSinceEvent;
        Container::VariableArray<TimelineEventRef> refs;
        uint32_t repeatJumps = 0;
        bool jumped;
        do
        {
            jumped = false;
            TimelineEvaluator::CollectEvents(timeline, position, upper, refs);
            if (includeMaxTick)
            {
                AppendMaxTickEvents(timeline, refs);
            }

            for (const auto& ref : refs)
            {
                // 再訪した寿命のキーも、通し再生と同じ順で反映する。
                if (ref.Kind == TimelineTrackKind::Lifecycle)
                {
                    outItems.push_back(ref);
                    continue;
                }

                const auto& track = timeline.Tracks[ref.TrackIndex];
                size_t itemCount;
                switch (ref.Kind)
                {
                case TimelineTrackKind::Event:
                    if (track.Event.Events[ref.ItemIndex].OnSkip != TimelineOnSkip::Run)
                    {
                        continue;
                    }
                    itemCount = track.Event.Events.size();
                    break;
                case TimelineTrackKind::Audio:
                    if (track.Audio.Cues[ref.ItemIndex].OnSkip != TimelineOnSkip::Run)
                    {
                        continue;
                    }
                    itemCount = track.Audio.Cues.size();
                    break;
                case TimelineTrackKind::Control:   itemCount = track.Control.Ops.size(); break;
                default: continue;
                }

                auto& mark = GetVisitMark(marks, timeline.Tracks.size(), ref, itemCount);
                if (ref.Kind != TimelineTrackKind::Control)
                {
                    if (mark == Unseen)
                    {
                        mark = Processed;
                        outItems.push_back(ref);
                        if (ref.Kind == TimelineTrackKind::Event)
                        {
                            controlsSinceEvent.clear();
                            Container::String key;
                            Container::String value;
                            if (host.TryPreviewStateEvent(track.Event.Events[ref.ItemIndex], readOverride, key, value))
                            {
                                overrides.insert_or_assign(key, value);
                            }
                        }
                    }
                    continue;
                }

                auto& controlMark = resolver ? mark : GetVisitMark(controlsSinceEvent, timeline.Tracks.size(), ref, itemCount);
                if (!resolver)
                {
                    if (controlMark == JumpTaken)
                    {
                        NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SKIP loop=1 track=%u item=%u スキップの経路が輪になり終端に届きません。", ref.TrackIndex, ref.ItemIndex);
                        outItems.clear();
                        return false;
                    }
                    if (controlMark == Processed)
                    {
                        continue;
                    }
                    controlMark = Processed;
                }

                TimelineTick destination = 0;
                if (ResolveCutsceneControlOp(timeline, track.Control.Ops[ref.ItemIndex], host, resolver, &overrides, destination))
                {
                    if (RecordJumpAndCheckLimit(mark, repeatJumps))
                    {
                        NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SKIP jump_limit=%u 同じ制御命令からの再ジャンプの回数が上限を超えたためスキップを中止しました。", CutsceneMaxJumpsPerAdvance);
                        outItems.clear();
                        return false;
                    }
                    controlMark = JumpTaken;
                    position = std::clamp(destination, TimelineTick{0}, end);
                    jumped = true;
                    break;
                }
            }
        } while (jumped);
        return true;
    }

    CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                          ICutsceneHost& host, ICutsceneBranchResolver* resolver, const ActorBinding& actors)
    {
        const TimelineTick end = std::max(timeline.Duration, TimelineTick{0});
        position = std::clamp(position, TimelineTick{0}, end);
        CutsceneAdvanceResult result{position};
        if (budgetTicks <= 0)
        {
            return result;
        }

        int64_t remaining = budgetTicks;
        uint32_t repeatJumps = 0;
        TrackVisitMarks marks;
        Container::VariableArray<TimelineEventRef> refs;
        for (;;)
        {
            const bool reachEnd = remaining >= end - position;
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
                const CutsceneDispatchContext context{ref.Tick, false};
                switch (ref.Kind)
                {
                case TimelineTrackKind::Event:
                    host.DispatchEvent(track.Event.Events[ref.ItemIndex], context);
                    break;
                case TimelineTrackKind::Audio:
                    host.PlayAudioCue(track.Audio.Cues[ref.ItemIndex], context);
                    break;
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
                    if (ResolveCutsceneControlOp(timeline, track.Control.Ops[ref.ItemIndex], host, resolver, nullptr, destination))
                    {
                        remaining -= ref.Tick - position;
                        position = std::clamp(destination, TimelineTick{0}, end);
                        result.bJumped = true;
                        jumped = true;
                        auto& mark = GetVisitMark(marks, timeline.Tracks.size(), ref, track.Control.Ops.size());
                        if (RecordJumpAndCheckLimit(mark, repeatJumps))
                        {
                            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_CONTROL jump_limit=%u 同じ制御命令からの再ジャンプの回数が上限を超えたため前進を停止しました。", CutsceneMaxJumpsPerAdvance);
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
