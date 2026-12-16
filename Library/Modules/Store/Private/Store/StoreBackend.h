// ストアごとの SDK を扱う実装と共通の処理を分ける。
#pragma once

#include "Container/String.h"
#include <cstdint>

namespace NorvesLib::Modules::Store
{
    /** @brief GameThread 専用。Steam など各ストアの SDK を使う側がこのインターフェースを実装する。 */
    class IStoreBackend
    {
    public:
        virtual ~IStoreBackend() = default;
        virtual const char* GetName() const = 0;
        virtual bool Initialize(Core::Container::String& outError) = 0;
        virtual void Shutdown() = 0;
        virtual void RunCallbacks() = 0;
        virtual bool UnlockAchievement(const Core::Container::String& apiName) = 0;
        virtual bool SetStat(const Core::Container::String& id, int32_t value) = 0;
        virtual bool SetStat(const Core::Container::String& id, float value) = 0;
        virtual bool StoreStats() = 0;
        virtual bool IsOverlayActive() const = 0;
        virtual Core::Container::String GetLanguage() const = 0;
    };
}
