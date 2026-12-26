// Logger の配送を診断ログのリングへ写すシンクを実装する。
#include "Diagnostics/LogRingSink.h"

#include "Diagnostics/DiagnosticLogRing.h"

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        // 書式ポインタを頻度制限のキーにし、書式が無いときはファイル名と行番号の FNV-1a ハッシュを使う。
        uint64_t GetFloodKey(const Logging::LogEntry& entry) noexcept
        {
            if (entry.format != nullptr)
            {
                return reinterpret_cast<uintptr_t>(entry.format);
            }

            if (entry.filename.empty() && entry.lineNumber == 0)
            {
                return 0;
            }

            constexpr uint64_t FnvOffsetBasis = 14695981039346656037ull;
            constexpr uint64_t FnvPrime = 1099511628211ull;
            uint64_t hash = FnvOffsetBasis;
            const char* filename = entry.filename.c_str();
            const size_t length = entry.filename.size();
            for (size_t offset = 0; offset < length; ++offset)
            {
                hash = (hash ^ static_cast<unsigned char>(filename[offset])) * FnvPrime;
            }

            // 行番号の下位バイトから順に混ぜ、同じファイル内の呼び出し箇所を区別する。
            const auto line = static_cast<uint32_t>(entry.lineNumber);
            for (unsigned int shift = 0; shift < 32; shift += 8)
            {
                hash = (hash ^ ((line >> shift) & 0xFFu)) * FnvPrime;
            }

            return hash != 0 ? hash : 1;
        }
    }

    void LogRingSink::OnLog(const Logging::LogEntry& entry) noexcept
    {
        if (entry.level < Logging::LogLevel::Info)
        {
            return;
        }

        const uint32_t line = entry.lineNumber > 0 ? static_cast<uint32_t>(entry.lineNumber) : 0;
        WriteDiagnosticLog(static_cast<uint8_t>(entry.level), entry.category.c_str(), line, entry.threadId,
                           GetFloodKey(entry), entry.message.c_str(), entry.message.size());
    }

} // namespace NorvesLib::Core::Diagnostics
