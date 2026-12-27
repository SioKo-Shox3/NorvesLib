// 外部への送信や状態の変更を行わずにストアの操作を受け付ける。
#include "Store/NullStoreBackend.h"

namespace NorvesLib::Modules::Store
{
    const char* NullStoreBackend::GetName() const
    {
        return "null";
    }

    bool NullStoreBackend::Initialize(Core::Container::String&)
    {
        return true;
    }

    void NullStoreBackend::Shutdown()
    {
    }

    void NullStoreBackend::RunCallbacks()
    {
    }

    bool NullStoreBackend::UnlockAchievement(const Core::Container::String&)
    {
        return true;
    }

    bool NullStoreBackend::SetStat(const Core::Container::String&, int32_t)
    {
        return true;
    }

    bool NullStoreBackend::SetStat(const Core::Container::String&, float)
    {
        return true;
    }

    bool NullStoreBackend::StoreStats()
    {
        return true;
    }

    bool NullStoreBackend::IsOverlayActive() const
    {
        return false;
    }

    Core::Container::String NullStoreBackend::GetLanguage() const
    {
        return {};
    }
}
