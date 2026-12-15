// カットシーンの通常再生とスキップで経路をたどる処理を定める。
#pragma once

#include "Cinematic/TimelineEvaluator.h"
#include "Container/Map.h"

namespace NorvesLib::Modules::Cinematic
{
    class ActorBinding;
    class ICutsceneBranchResolver;
    class ICutsceneHost;

    /// 1 回の前進またはスキップで、既に飛んだ制御命令から許す再ジャンプの合計回数。
    inline constexpr uint32_t CutsceneMaxJumpsPerAdvance = 4096;

    struct CutsceneAdvanceResult
    {
        TimelineTick Position = 0;       // 次に処理する tick。終端まで処理した場合は Duration。
        bool bJumped = false;            // 制御トラックで 1 回以上ジャンプした。
        bool bReachedEnd = false;        // 終端の tick にある項目まで処理した。
        bool bJumpLimitExceeded = false; // 再ジャンプの上限を超え、飛び先の処理前に停止した。
    };

    using CutsceneStateOverrides = Container::Map<Container::String, Container::String>;

    /// 制御命令の飛び先を解決できたとき、その tick を返す。
    /// 分岐の値は resolver、スキップ経路で控えた値、ホストの状態の順に調べる。
    [[nodiscard]] bool ResolveCutsceneControlOp(const Timeline& timeline, const TimelineControlOp& op, const ICutsceneHost& host,
                                                ICutsceneBranchResolver* resolver, const CutsceneStateOverrides* overrides,
                                                TimelineTick& outTargetTick);

    /// position から経路をたどり、ホストには何も送らずに項目を経路順で outItems に集める。
    /// 寿命のキーは通るたびに、onSkip=run のイベントと音は項目ごとに一度だけ集める。
    /// イベントによる状態の変更は後続の分岐のために控え、実際の送信は終端の状態を書いた後に行う。
    /// 経路が輪になるか再ジャンプの上限を超えたら、outItems を空にして false を返す。
    [[nodiscard]] bool CollectCutsceneSkipPath(const Timeline& timeline, TimelineTick position, const ICutsceneHost& host,
                                               ICutsceneBranchResolver* resolver, Container::VariableArray<TimelineEventRef>& outItems);

    /// 通常再生を position から budgetTicks だけ進め、区間内の項目を順に処理する。
    [[nodiscard]] CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                                        ICutsceneHost& host, ICutsceneBranchResolver* resolver,
                                                        const ActorBinding& actors);
}
