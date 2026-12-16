// AngelScript の呼び出しごとに実行時間を見張り、期限を過ぎたら実行を止める。
#include "Scripting/ScriptExecutionWatch.h"

#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Scripting
{
    void StartExecutionWatch(ScriptExecutionWatch& watch, float timeBudgetMilliseconds)
    {
        watch.Start = std::chrono::steady_clock::now();
        watch.TimeBudgetMilliseconds = timeBudgetMilliseconds;
        watch.LinesUntilClockCheck = 0;
        watch.bTimedOut = false;
        watch.bHasDeadline = timeBudgetMilliseconds > 0.0f;
        if (watch.bHasDeadline)
        {
            const double budget = static_cast<double>(timeBudgetMilliseconds) < kMaxTimeBudgetMilliseconds
                ? static_cast<double>(timeBudgetMilliseconds)
                : kMaxTimeBudgetMilliseconds;
            watch.Deadline = watch.Start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                               std::chrono::duration<double, std::milli>(budget));
        }
    }

    double FinishExecutionWatch(ScriptExecutionWatch& watch)
    {
        const auto now = std::chrono::steady_clock::now();
        watch.bTimedOut = watch.bTimedOut || (watch.bHasDeadline && now >= watch.Deadline);
        return std::chrono::duration<double, std::milli>(now - watch.Start).count();
    }

    void ScriptLineCallback(asIScriptContext* context, void*)
    {
        if (context == nullptr)
        {
            return;
        }

        auto* watch = static_cast<ScriptExecutionWatch*>(context->GetUserData(kExecutionWatchUserDataType));
        if (watch == nullptr || !watch->bHasDeadline)
        {
            return;
        }
        // 同じコンテキストで基底クラスのデストラクタに進んでも、期限切れなら止める
        if (watch->bTimedOut)
        {
            context->Abort();
            return;
        }
        if (watch->LinesUntilClockCheck > 0)
        {
            --watch->LinesUntilClockCheck;
            return;
        }

        watch->LinesUntilClockCheck = kLinesPerClockCheck - 1;
        if (std::chrono::steady_clock::now() >= watch->Deadline)
        {
            watch->bTimedOut = true;
            context->Abort();
        }
    }

    asIScriptContext* CreateWatchedContext(asIScriptEngine& engine)
    {
        asIScriptContext* context = engine.CreateContext();
        if (context == nullptr)
        {
            return nullptr;
        }
        if (context->SetLineCallback(asFUNCTION(ScriptLineCallback), nullptr, asCALL_CDECL) < 0)
        {
            context->Release();
            return nullptr;
        }
        return context;
    }

    void LogScriptTimeout(const char* path, const char* className, const char* functionName,
                          const ScriptExecutionWatch& watch, double elapsedMilliseconds)
    {
        NORVES_LOG_WARNING("Scripting",
                           "SCRIPT_TIMEOUT path=%s class=%s function=%s budget_ms=%.3f elapsed_ms=%.3f",
                           path, className, functionName,
                           static_cast<double>(watch.TimeBudgetMilliseconds), elapsedMilliseconds);
    }
} // 名前空間 NorvesLib::Core::Scripting
