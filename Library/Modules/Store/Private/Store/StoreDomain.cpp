// 実績の重複解除を抑え、保存要求とオーバーレイの変化を Tick で処理する。
#include "Store/StoreDomain.h"
#include "Store/NullStoreBackend.h"
#include "Logging/LogMacros.h"
#include <utility>

namespace NorvesLib::Modules::Store
{
    using Core::Container::MakeUnique;
    using Core::Container::String;
    using Core::Container::StringView;
    using Core::Container::TUniquePtr;

    StoreDomain::StoreDomain(TUniquePtr<IStoreBackend> backend, StoreAchievementTable table)
        : m_Backend(std::move(backend)), m_Table(std::move(table))
    {
    }

    StoreDomain::~StoreDomain()
    {
        Shutdown();
    }

    StoreResult StoreDomain::Initialize()
    {
        if (IsInitialized())
        {
            return StoreResult::Success;
        }
        if (!m_Backend || m_State == State::ShuttingDown)
        {
            return StoreResult::InvalidState;
        }

        String error;
        if (!m_Backend->Initialize(error))
        {
            NORVES_LOG_ERROR("Store", "STORE_INIT result=failed backend=%s detail=\"%s\"", GetBackendName(), error.c_str());
            return StoreResult::BackendError;
        }
        m_bOverlayActive = m_Backend->IsOverlayActive();
        m_State = State::Initialized;
        NORVES_LOG_INFO("Store", "STORE_INIT result=ok backend=%s achievements=%zu", GetBackendName(), m_Table.GetCount());
        return StoreResult::Success;
    }

    void StoreDomain::Shutdown()
    {
        if (!IsInitialized())
        {
            return;
        }
        // 閉じた通知の受け手が再び Shutdown を呼んでも、バックエンドの停止は一度に限る。
        m_State = State::ShuttingDown;
        if (m_bOverlayActive)
        {
            m_bOverlayActive = false;
            m_OnOverlayActiveChanged.Broadcast(false);
        }
        m_bStoreStatsPending = false;
        m_Unlocked.clear();
        m_Backend->Shutdown();
        m_State = State::Stopped;
    }

    bool StoreDomain::IsInitialized() const
    {
        return m_State == State::Initialized;
    }

    void StoreDomain::Tick(float)
    {
        if (!IsInitialized())
        {
            return;
        }

        m_Backend->RunCallbacks();
        if (m_bStoreStatsPending)
        {
            m_bStoreStatsPending = false;
            if (!m_Backend->StoreStats())
            {
                NORVES_LOG_WARNING("Store", "STORE_STATS result=failed backend=%s 実績と統計を保存できませんでした。", GetBackendName());
            }
        }

        const bool active = m_Backend->IsOverlayActive();
        if (active != m_bOverlayActive)
        {
            m_bOverlayActive = active;
            m_OnOverlayActiveChanged.Broadcast(active);
        }
    }

    StoreResult StoreDomain::UnlockAchievement(StringView internalId)
    {
        if (!IsInitialized())
        {
            return StoreResult::InvalidState;
        }
        if (internalId.empty())
        {
            return StoreResult::InvalidArgument;
        }

        const String* apiName = m_Table.FindApiName(internalId);
        if (!apiName)
        {
            NORVES_LOG_WARNING("Store", "STORE_ACHIEVEMENT unknown id=\"%s\"", String(internalId).c_str());
            return StoreResult::NotFound;
        }
        if (m_Unlocked.contains(apiName))
        {
            return StoreResult::Success;
        }
        if (!m_Backend->UnlockAchievement(*apiName))
        {
            return StoreResult::BackendError;
        }

        m_Unlocked.insert(apiName);
        m_bStoreStatsPending = true;
        return StoreResult::Success;
    }

    StoreResult StoreDomain::SetStat(StringView id, int32_t value)
    {
        if (!IsInitialized())
        {
            return StoreResult::InvalidState;
        }
        if (id.empty())
        {
            return StoreResult::InvalidArgument;
        }
        return m_Backend->SetStat(String(id), value) ? StoreResult::Success : StoreResult::BackendError;
    }

    StoreResult StoreDomain::SetStat(StringView id, float value)
    {
        if (!IsInitialized())
        {
            return StoreResult::InvalidState;
        }
        if (id.empty())
        {
            return StoreResult::InvalidArgument;
        }
        return m_Backend->SetStat(String(id), value) ? StoreResult::Success : StoreResult::BackendError;
    }

    StoreResult StoreDomain::StoreStats()
    {
        if (!IsInitialized())
        {
            return StoreResult::InvalidState;
        }
        m_bStoreStatsPending = true;
        return StoreResult::Success;
    }

    bool StoreDomain::IsOverlayActive() const
    {
        return m_bOverlayActive;
    }

    String StoreDomain::GetLanguage() const
    {
        return IsInitialized() ? m_Backend->GetLanguage() : String{};
    }

    const char* StoreDomain::GetBackendName() const
    {
        return m_Backend ? m_Backend->GetName() : "none";
    }

    Core::MulticastDelegate<bool>& StoreDomain::OnOverlayActiveChanged()
    {
        return m_OnOverlayActiveChanged;
    }

    TUniquePtr<IStoreService> CreateStoreDomain(TUniquePtr<IStoreBackend> backend, StoreAchievementTable table)
    {
        return MakeUnique<StoreDomain>(std::move(backend), std::move(table));
    }

    TUniquePtr<IStoreService> CreateNullStoreService(StoreAchievementTable table)
    {
        return CreateStoreDomain(MakeUnique<NullStoreBackend>(), std::move(table));
    }
}
