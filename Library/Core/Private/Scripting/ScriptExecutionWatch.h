// AngelScript の呼び出しごとに実行時間を見張るための状態と関数を宣言する。
#pragma once

#include <angelscript.h>
#include <chrono>
#include <cstdint>

namespace NorvesLib::Core::Scripting
{
    /// 1 回の呼び出しの見張り。直接の実行中、またはエンジンがコンテキストを借りている間に使う
    struct ScriptExecutionWatch
    {
        std::chrono::steady_clock::time_point Start;
        std::chrono::steady_clock::time_point Deadline;
        float TimeBudgetMilliseconds = 0.0f;
        uint32_t LinesUntilClockCheck = 0;
        bool bHasDeadline = false;
        bool bTimedOut = false;
    };

    /// 見張りを置くユーザーデータの種類の番号（AngelScript のアドオンの番号と重ならない値）
    inline constexpr asPWORD kExecutionWatchUserDataType = 0x4E4C5357u;
    /// 時計を読む間隔（行の数）。期限を越えてから止めるまでに進むのは最大でこの行数
    inline constexpr uint32_t kLinesPerClockCheck = 8;
    /// 上限の時間の換算で溢れないよう、これより長い上限は 1 日に丸める
    inline constexpr double kMaxTimeBudgetMilliseconds = 86400000.0;

    /// 見張りを開始する。時間の上限が正のときだけ期限を設定する。
    void StartExecutionWatch(ScriptExecutionWatch& watch, float timeBudgetMilliseconds);

    /// 終了時にも期限を確認し、経過時間をミリ秒で返す。
    double FinishExecutionWatch(ScriptExecutionWatch& watch);

    /// 行のコールバック。期限を過ぎたら印を立てて止める（無限ループで Game を固めない）
    void ScriptLineCallback(asIScriptContext* context, void*);

    /// 行のコールバックを付けたコンテキストを作る（束縛ごとの使い回しと、入れ子の一時の呼び出しで使う）
    asIScriptContext* CreateWatchedContext(asIScriptEngine& engine);

    /// 時間の上限を超えた呼び出しの情報と経過時間を警告ログに記録する。
    void LogScriptTimeout(const char* path, const char* className, const char* functionName,
                          const ScriptExecutionWatch& watch, double elapsedMilliseconds);
} // 名前空間 NorvesLib::Core::Scripting
