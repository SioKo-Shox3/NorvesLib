// カットシーンの通常再生の区間処理とスキップの経路収集を定める。
#pragma once

#include "Cinematic/TimelineEvaluator.h"

namespace NorvesLib::Modules::Cinematic
{
    class ActorBinding;
    class ICutsceneBranchResolver;
    class ICutsceneHost;

    /// 1 回の前進またはスキップの経路収集で、既に飛んだ制御命令から許す再ジャンプの合計回数。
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

    /// スキップの経路を position から終端までたどり、送る項目を経路の順に outItems へ集める。
    /// 寿命の項目は着くたびに、onSkip=run のイベント・音は項目ごとに一回だけ集める。
    /// host からは分岐の値だけを読む。resolver があれば制御命令に着くたびに飛び先を解決する。
    /// resolver がない場合は飛んだ命令に再び着くと打ち切り、ある場合は再ジャンプの上限を超えると打ち切る。
    /// 打ち切った場合は outItems を空にして false を返す。
    [[nodiscard]] bool CollectCutsceneSkipPath(const Timeline& timeline, TimelineTick position, const ICutsceneHost& host,
                                               ICutsceneBranchResolver* resolver, Container::VariableArray<TimelineEventRef>& outItems);

    /// 通常再生を position から budgetTicks だけ進め、区間内の項目を順に処理する。
    [[nodiscard]] CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                                        ICutsceneHost& host, ICutsceneBranchResolver* resolver,
                                                        const ActorBinding& actors);
}
