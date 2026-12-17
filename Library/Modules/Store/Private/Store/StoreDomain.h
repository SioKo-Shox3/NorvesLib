// ストアの初期化から停止まで、実績の解除記録と保存要求を管理する。
#pragma once

#include "Store/IStoreService.h"
#include "Store/StoreBackend.h"
#include "Container/UnorderedSet.h"

namespace NorvesLib::Modules::Store
{
    /** @brief GameThread 専用。ストアに共通する処理を行い、外部とのやり取りをバックエンドに任せる。 */
    class StoreDomain final : public IStoreService
    {
    public:
        StoreDomain(Core::Container::TUniquePtr<IStoreBackend> backend, StoreAchievementTable table);
        ~StoreDomain() override;

        StoreResult Initialize() override;
        void Shutdown() override;
        bool IsInitialized() const override;
        void Tick(float deltaSeconds) override;
        StoreResult UnlockAchievement(Core::Container::StringView internalId) override;
        StoreResult SetStat(Core::Container::StringView id, int32_t value) override;
        StoreResult SetStat(Core::Container::StringView id, float value) override;
        StoreResult StoreStats() override;
        bool IsOverlayActive() const override;
        Core::Container::String GetLanguage() const override;
        const char* GetBackendName() const override;
        Core::MulticastDelegate<bool>& OnOverlayActiveChanged() override;

    private:
        enum class State : uint8_t
        {
            Stopped,
            Initialized,
            ShuttingDown
        };

        Core::Container::TUniquePtr<IStoreBackend> m_Backend;
        const StoreAchievementTable m_Table;
        // 対応表は生成後に変わらないので、各 ID に固有の API 名のアドレスで解除済みか判定できる。
        Core::Container::UnorderedSet<const Core::Container::String*> m_Unlocked;
        Core::MulticastDelegate<bool> m_OnOverlayActiveChanged;
        State m_State = State::Stopped;
        bool m_bStoreStatsPending = false;
        bool m_bOverlayActive = false;
    };

    /** @brief GameThread でバックエンドと実績の対応表を受け取り、未初期化のサービスを作る。 */
    [[nodiscard]] Core::Container::TUniquePtr<IStoreService> CreateStoreDomain(
        Core::Container::TUniquePtr<IStoreBackend> backend, StoreAchievementTable table);
}
