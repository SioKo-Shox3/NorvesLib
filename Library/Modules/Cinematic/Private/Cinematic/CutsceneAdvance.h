// カットシーンの通常再生の区間処理とスキップの経路収集を定める。
#pragma once

#include "Cinematic/TimelineEvaluator.h"

namespace NorvesLib::Modules::Cinematic
{
    class ActorBinding;
    class ICutsceneBranchResolver;
    class ICutsceneHost;

    /// 1 回の前進で許すジャンプの回数。同じ tick に戻り続ける分岐などを打ち切る。
    inline constexpr uint32_t CutsceneMaxJumpsPerAdvance = 4096;

    struct CutsceneAdvanceResult
    {
        TimelineTick Position = 0;       // 次に処理する tick。終端まで処理した場合は Duration。
        bool bJumped = false;            // 制御トラックで 1 回以上ジャンプした。
        bool bReachedEnd = false;        // 終端の tick にある項目まで処理した。
        bool bJumpLimitExceeded = false; // ジャンプの上限を超え、飛び先の処理前に停止した。
    };

    /// 制御命令の飛び先を解決できたとき、その tick を返す。
    [[nodiscard]] bool ResolveCutsceneControlOp(const Timeline& timeline, const TimelineControlOp& op, const ICutsceneHost& host,
                                                ICutsceneBranchResolver* resolver, TimelineTick& outTargetTick);

    /// スキップの経路を position から終端までたどり、送る項目を経路の順に outItems へ集める。
    /// host からは分岐の値だけを読む。終端に届かなければ outItems を空にして false を返す。
    [[nodiscard]] bool CollectCutsceneSkipPath(const Timeline& timeline, TimelineTick position, const ICutsceneHost& host,
                                               ICutsceneBranchResolver* resolver, Container::VariableArray<TimelineEventRef>& outItems);

    /// 通常再生を position から budgetTicks だけ進め、区間内の項目を順に処理する。
    [[nodiscard]] CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                                        ICutsceneHost& host, ICutsceneBranchResolver* resolver,
                                                        const ActorBinding& actors);
}
