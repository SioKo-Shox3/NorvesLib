// 起動引数とストアの状態から、起動を続けるかどうかを決める。
#include "Store/StorePreflight.h"

#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Modules::Store
{
    using Core::Boot::PreflightResult;

    PreflightResult DecidePreflight(bool bRestartRequested, bool bInitSucceeded,
                                    bool bSkipRequested, bool bDevelopmentBuild)
    {
        if (bSkipRequested && bDevelopmentBuild)
        {
            return PreflightResult::Continue;
        }
        if (bRestartRequested)
        {
            return PreflightResult::ExitSuccess;
        }
        if (!bInitSucceeded)
        {
            return PreflightResult::Fail;
        }
        return PreflightResult::Continue;
    }

    bool HasNoStoreArgument(const Core::Boot::BootConfig& config)
    {
        for (const auto& argument : config.Arguments)
        {
            if (argument == "--no-store")
            {
                return true;
            }
        }
        return false;
    }

    Core::Boot::PreflightOutcome RunStorePreflight(const Core::Boot::BootConfig& config)
    {
        constexpr bool bDevelopmentBuild = NORVES_BUILD_DEVELOPMENT != 0;
        const bool bSkip = HasNoStoreArgument(config);

        // Null は再起動を要求せず、初期化は常に成功する。
        constexpr bool bRestartRequested = false;
        constexpr bool bInitSucceeded = true;
        Core::Boot::PreflightOutcome outcome;
        outcome.Result = DecidePreflight(bRestartRequested, bInitSucceeded, bSkip, bDevelopmentBuild);
        switch (outcome.Result)
        {
        case PreflightResult::Continue:
            if (bSkip && bDevelopmentBuild)
            {
                NORVES_LOG_INFO("Store", "STORE_PREFLIGHT skipped=1 source=no-store");
            }
            else
            {
                NORVES_LOG_INFO("Store", "STORE_PREFLIGHT backend=null result=continue");
            }
            break;
        case PreflightResult::ExitSuccess:
            NORVES_LOG_INFO("Store", "STORE_PREFLIGHT result=exit_success reason=restart_via_store");
            break;
        case PreflightResult::Fail:
            outcome.Reason = reinterpret_cast<const char*>(
                u8"ストアの初期化に失敗しました。ストアのクライアントが起動しているか確かめてください。");
            break;
        }
        return outcome;
    }
}
