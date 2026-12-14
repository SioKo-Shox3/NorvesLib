// カットシーンの通常再生とスキップで経路をたどる処理を定める。
#pragma once

#include "Cinematic/TimelineEvaluator.h"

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

    /// 制御命令の飛び先を解決できたとき、その tick を返す。
    [[nodiscard]] bool ResolveCutsceneControlOp(const Timeline& timeline, const TimelineControlOp& op, const ICutsceneHost& host,
                                                ICutsceneBranchResolver* resolver, TimelineTick& outTargetTick);

    /// position から経路をたどり、onSkip=run のイベントと音を項目ごとに一度だけ送る。
    /// 後続の分岐は配送後の状態を読む。寿命のキーは通るたびに経路順で outLifecycleKeys に追加する。
    /// resolver がない場合、イベントを送らずに同じジャンプ元に戻ると経路が輪になったと判定する。
    /// 経路が輪になった場合や再ジャンプの上限を超えた場合は、スキップを打ち切る。
    /// 打ち切ると outLifecycleKeys を空にして false を返す。送信済みのイベントと音は取り消さない。
    [[nodiscard]] bool WalkCutsceneSkipPath(const Timeline& timeline, TimelineTick position, ICutsceneHost& host,
                                            ICutsceneBranchResolver* resolver, Container::VariableArray<TimelineEventRef>& outLifecycleKeys);

    /// 通常再生を position から budgetTicks だけ進め、区間内の項目を順に処理する。
    [[nodiscard]] CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                                        ICutsceneHost& host, ICutsceneBranchResolver* resolver,
                                                        const ActorBinding& actors);
}
