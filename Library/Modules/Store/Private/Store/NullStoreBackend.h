// ストアに接続せず、実績や統計を保存しないバックエンドを定義する。
#pragma once

#include "Store/StoreBackend.h"

namespace NorvesLib::Modules::Store
{
    /** @brief GameThread 専用。すべての操作を受け付け、オーバーレイは常に閉じた状態とする。 */
    class NullStoreBackend final : public IStoreBackend
    {
    public:
        const char* GetName() const override;
        bool Initialize(Core::Container::String& outError) override;
        void Shutdown() override;
        void RunCallbacks() override;
        bool UnlockAchievement(const Core::Container::String& apiName) override;
        bool SetStat(const Core::Container::String& id, int32_t value) override;
        bool SetStat(const Core::Container::String& id, float value) override;
        bool StoreStats() override;
        bool IsOverlayActive() const override;
        Core::Container::String GetLanguage() const override;
    };
}
