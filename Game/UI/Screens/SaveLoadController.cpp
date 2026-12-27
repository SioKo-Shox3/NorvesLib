// 手動セーブの完了を受け取り、選択したスロットの進行を既存のセッションに読み込む。
#include "SaveLoadController.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Save/SaveService.h"
#include "Session/GameSession.h"

namespace Game::UI
{
    namespace Container = NorvesLib::Core::Container;
    namespace CoreSave = NorvesLib::Core::Save;

    void SaveLoadController::Attach(CoreSave::SaveService& service, Game::Session::GameSession* session,
                                    const Container::String& saveDirectory)
    {
        Detach();
        m_SaveDirectory = saveDirectory;
        m_Service = &service;
        m_Session = session;
        m_Service->OnWriteCompleted().Add(this, &SaveLoadController::OnWriteCompleted);
    }

    void SaveLoadController::Detach()
    {
        if (m_Service)
        {
            m_Service->OnWriteCompleted().Remove(this, &SaveLoadController::OnWriteCompleted);
        }
        m_Service = nullptr;
        m_Session = nullptr;
        m_SaveDirectory.clear();
        m_SaveState = ESaveRequestState::Idle;
    }

    bool SaveLoadController::RequestSave(uint32_t slot)
    {
        if (IsBusy() || m_SaveState == ESaveRequestState::Saving)
        {
            return false;
        }
        if (!m_Service || m_SaveDirectory.empty())
        {
            m_SaveState = ESaveRequestState::Failed;
            return false;
        }

        m_CompletedAtRequest = m_Service->GetCompletedWriteCount();
        m_Service->Save(slot);
        // サービス側で保存先が未設定の場合、Save は予約を残さない。
        if (!m_Service->HasPendingRequests())
        {
            m_SaveState = ESaveRequestState::Failed;
            return false;
        }

        m_RequestedSlot = slot;
        m_SaveState = ESaveRequestState::Saving;
        return true;
    }

    void SaveLoadController::Tick()
    {
        // 書き込み済みで通知待ちの間も完了数は増えている。スナップショット作成失敗時は増えない。
        if (m_SaveState == ESaveRequestState::Saving && !IsBusy() &&
            m_Service->GetCompletedWriteCount() == m_CompletedAtRequest)
        {
            m_SaveState = ESaveRequestState::Failed;
        }
    }

    void SaveLoadController::OnWriteCompleted(const CoreSave::SaveWriteReport& report)
    {
        if (m_SaveState != ESaveRequestState::Saving || report.Target != CoreSave::SaveWriteTarget::Slot ||
            report.Slot != m_RequestedSlot)
        {
            return;
        }
        // 予約前に書き込みを終えた同じスロットの通知は除く。
        if (m_Service->GetCompletedWriteCount() != m_CompletedAtRequest)
        {
            m_SaveState = report.Result.bSuccess ? ESaveRequestState::Saved : ESaveRequestState::Failed;
        }
    }

    void SaveLoadController::AcknowledgeSaveResult()
    {
        if (m_SaveState == ESaveRequestState::Saved || m_SaveState == ESaveRequestState::Failed)
        {
            m_SaveState = ESaveRequestState::Idle;
        }
    }

    bool SaveLoadController::IsBusy() const
    {
        return m_Service && (m_Service->IsWriteInFlight() || m_Service->HasPendingRequests());
    }

    bool SaveLoadController::Load(uint32_t slot)
    {
        if (!CanLoad() || IsBusy())
        {
            return false;
        }

        const uint32_t previousSlot = m_Session->GetCurrentSlot();
        m_Session->SetCurrentSlot(slot);
        if (!m_Session->BeginContinue(*m_Service))
        {
            m_Session->SetCurrentSlot(previousSlot);
            return false;
        }
        return true;
    }

    bool SaveLoadController::ReadSummaries(uint32_t firstSlot, uint32_t count,
                                           Container::VariableArray<SaveSlotSummary>& out) const
    {
        return ReadSaveSlotSummaries(m_SaveDirectory, firstSlot, count,
                                     NorvesLib::Core::GEngine.GetGameStateStore(), out);
    }
} // namespace Game::UI
