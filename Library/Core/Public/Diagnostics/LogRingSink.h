#pragma once

#include "Logging/LogTypes.h"

namespace NorvesLib::Core::Diagnostics
{
    /**
     * @brief Logger が配送するログを DiagnosticLogRing へ写すシンク
     *
     * Info 以上だけを受け取り、書式化とコピーには snprintf と memcpy だけを使う。
     * 例外を投げず、Logger へ再入しない。開発ビルドの LaunchApplication で登録する。
     */
    class LogRingSink final : public Logging::ILogSink
    {
    public:
        LogRingSink() = default;
        ~LogRingSink() override = default;
        LogRingSink(const LogRingSink&) = delete;
        LogRingSink& operator=(const LogRingSink&) = delete;

        void OnLog(const Logging::LogEntry& entry) noexcept override;
    };

} // namespace NorvesLib::Core::Diagnostics
