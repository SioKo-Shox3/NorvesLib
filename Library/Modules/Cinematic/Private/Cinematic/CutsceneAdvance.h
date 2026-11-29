// カットシーンの通常再生とスキップに共通する区間処理と分岐の結果を定める。
#pragma once

#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    class ActorBinding;
    class ICutsceneBranchResolver;
    class ICutsceneHost;

    enum class CutsceneAdvanceMode : uint8_t { Play, Skip };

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

    /// position から budgetTicks だけ進める。スキップ時は終端まで進める。
    [[nodiscard]] CutsceneAdvanceResult AdvanceCutscene(const Timeline& timeline, TimelineTick position, int64_t budgetTicks,
                                                        CutsceneAdvanceMode mode, ICutsceneHost& host,
                                                        ICutsceneBranchResolver* resolver, const ActorBinding& actors);
}
