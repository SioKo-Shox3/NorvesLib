// ストア操作の結果とログ用の表記を定義する。
#pragma once

#include <cstdint>

namespace NorvesLib::Modules::Store
{
    /** @brief GameThread で呼び出すストア操作の結果。 */
    enum class StoreResult : uint8_t
    {
        Success,
        InvalidState,
        InvalidArgument,
        NotFound,
        BackendError
    };

    /** @brief GameThread で操作結果をログ用のキーに変換する。 */
    inline const char* ToString(StoreResult result)
    {
        switch (result)
        {
        case StoreResult::Success: return "success";
        case StoreResult::InvalidState: return "invalid_state";
        case StoreResult::InvalidArgument: return "invalid_argument";
        case StoreResult::NotFound: return "not_found";
        case StoreResult::BackendError: return "backend_error";
        }
        return "unknown";
    }
}
