#include "GameModes/AssetPreview/AssetPreviewLoadProfile.h"

#if NORVES_BUILD_DEVELOPMENT

#include <algorithm>
#include <charconv>
#include <cmath>

using NorvesLib::Core::Container::StringView;

namespace Game::GameModes
{
    namespace
    {
        constexpr size_t kMaxRecords = 256;

        template <typename T>
        bool ParseNumber(StringView value, T& outValue)
        {
            const auto parsed = std::from_chars(value.begin(), value.end(), outValue);
            return parsed.ec == std::errc{} && parsed.ptr == value.end();
        }
    } // namespace

    bool ParseAssetPreviewFinalizeLog(StringView message, uint32_t& outRequestId, double& outMilliseconds)
    {
        bool bFinalize = false;
        bool bSuccess = false;
        bool bHasId = false;
        bool bHasTime = false;
        uint32_t requestId = 0;
        double milliseconds = 0.0;

        // debug_name と path の引用符内にある空白では項目を区切らない。
        bool bQuoted = false;
        size_t start = 0;
        for (size_t i = 0; i <= message.size(); ++i)
        {
            if (i < message.size())
            {
                const char ch = message[i];
                if (ch == '"')
                {
                    bQuoted = !bQuoted;
                }
                if (bQuoted || (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n'))
                {
                    continue;
                }
            }

            const StringView field = message.substr(start, i - start);
            start = i + 1;
            const size_t separator = field.find('=');
            if (separator == StringView::npos)
            {
                continue;
            }

            const StringView key = field.substr(0, separator);
            const StringView value = field.substr(separator + 1);
            if (key.compare("stage") == 0)
            {
                bFinalize = value.compare("model_finalize_total") == 0;
            }
            else if (key.compare("success") == 0)
            {
                bSuccess = value.compare("1") == 0;
            }
            else if (key.compare("request_id") == 0)
            {
                bHasId = ParseNumber(value, requestId);
            }
            else if (key.compare("ms") == 0)
            {
                bHasTime = ParseNumber(value, milliseconds);
            }
        }

        if (bQuoted || !bFinalize || !bSuccess || !bHasId || !bHasTime || !std::isfinite(milliseconds) ||
            milliseconds < 0.0)
        {
            return false;
        }
        outRequestId = requestId;
        outMilliseconds = milliseconds;
        return true;
    }

    AssetPreviewLoadProfileTap::AssetPreviewLoadProfileTap()
    {
        // ログの配送中に配列の領域を確保せずに済むようにする。
        m_Records.reserve(kMaxRecords);
    }

    void AssetPreviewLoadProfileTap::OnLog(const NorvesLib::Core::Logging::LogEntry& entry)
    {
        if (entry.category != "AssetLoadProfile")
        {
            return;
        }

        // ModelAssetRuntime の非同期要求は main_render を使う。同期処理の ID は 0。
        constexpr StringView prefix = "stage=model_finalize_total role=main_render ";
        const StringView message(entry.message);
        uint32_t requestId = 0;
        double milliseconds = 0.0;
        if (message.size() < prefix.size() || message.substr(0, prefix.size()) != prefix ||
            !ParseAssetPreviewFinalizeLog(message, requestId, milliseconds) || requestId == 0)
        {
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        // 更新した要求も末尾に置き、先頭を常に最も古い記録にする。
        const auto found = std::ranges::find(m_Records, requestId, &Record::RequestId);
        if (found != m_Records.end())
        {
            m_Records.erase(found);
        }
        else if (m_Records.size() == kMaxRecords)
        {
            m_Records.erase(m_Records.begin());
        }
        m_Records.push_back({requestId, milliseconds});
    }

    bool AssetPreviewLoadProfileTap::TryGetFinalizeMilliseconds(uint32_t requestId, double& outMilliseconds) const
    {
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        const auto found = std::ranges::find(m_Records, requestId, &Record::RequestId);
        if (found == m_Records.end())
        {
            return false;
        }
        outMilliseconds = found->Milliseconds;
        return true;
    }

    void AssetPreviewLoadProfileTap::Clear()
    {
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        m_Records.clear();
    }
} // namespace Game::GameModes

#endif
