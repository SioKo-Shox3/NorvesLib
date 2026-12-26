// 手動セーブの状態と、スロットの一覧取得・ロードの操作を定義する。
#pragma once

#include "SaveSlotSummary.h"

namespace NorvesLib::Core::Save
{
    class SaveService;
    struct SaveWriteReport;
} // namespace NorvesLib::Core::Save

namespace Game::Session
{
    class GameSession;
} // namespace Game::Session

namespace Game::UI
{
    enum class ESaveRequestState : uint8_t
    {
        Idle,
        Saving,
        Saved,
        Failed
    };

    /// GameThread 専用。サービスとセッションは Detach まで借り、保存先のパスはコピーする。
    class SaveLoadController
    {
    public:
        SaveLoadController() = default;
        ~SaveLoadController() { Detach(); }
        SaveLoadController(const SaveLoadController&) = delete;
        SaveLoadController& operator=(const SaveLoadController&) = delete;

        void Attach(NorvesLib::Core::Save::SaveService& service, Game::Session::GameSession* session,
                    const NorvesLib::Core::Container::String& saveDirectory);
        void Detach();

        /// 予約できたら true を返す。書き込みの結果は GetSaveState で受け取る。
        bool RequestSave(uint32_t slot);
        void Tick();
        ESaveRequestState GetSaveState() const { return m_SaveState; }
        void AcknowledgeSaveResult();

        /// 自動保存を含め、保存待ちか書き込み中はロードと一覧の再読を避ける。
        bool IsBusy() const;
        bool CanLoad() const { return m_Session != nullptr; }
        bool Load(uint32_t slot);
        bool ReadSummaries(uint32_t firstSlot, uint32_t count,
                           NorvesLib::Core::Container::VariableArray<SaveSlotSummary>& out) const;

    private:
        void OnWriteCompleted(const NorvesLib::Core::Save::SaveWriteReport& report);

        NorvesLib::Core::Save::SaveService* m_Service = nullptr;
        Game::Session::GameSession* m_Session = nullptr;
        NorvesLib::Core::Container::String m_SaveDirectory;
        ESaveRequestState m_SaveState = ESaveRequestState::Idle;
        uint32_t m_RequestedSlot = 0;
        uint64_t m_CompletedAtRequest = 0;
    };
} // namespace Game::UI
