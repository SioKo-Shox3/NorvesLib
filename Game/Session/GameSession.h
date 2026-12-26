// ゲームの進行設定と、各ゲームモードで共有する状態を定義する。
#pragma once

#include "Core/Public/Container/String.h"
#include "Core/Public/Delegate/Delegate.h"
#include "Core/Public/Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::Core::Save
{
    class GameStateStore;
    class SaveService;
} // namespace NorvesLib::Core::Save

namespace Game::Save
{
    struct ProgressSaveData;
} // namespace Game::Save

namespace Game::Session
{
    /// 実際の進行やストアを変えずに、撃破状態と保存値を適用できるか調べる。
    bool CanApplyProgressSaveData(const Game::Save::ProgressSaveData& data,
                                  const NorvesLib::Core::Save::GameStateStore& store);

    enum class EGameFlowStage : uint8_t
    {
        None,
        Title,
        InGame,
        PauseMenu,
        ConfirmQuit,
        Ending
    };

    /// 現在の段階をログに記録するときの名前を返す。
    const char* GetGameFlowStageName(EGameFlowStage stage);

    /// 確認画面でプレイヤーに尋ねる内容。
    enum class EGameFlowConfirm : uint8_t
    {
        QuitGame,
        ReturnToTitle
    };

    struct GameFlowConfig
    {
        NorvesLib::Core::Container::String InGameScene = "rendering3dtest"; ///< Game/Scenes/SceneCatalog.h のシーン ID
        uint32_t SaveSlot = 0;
        /// プレイの完了を表す状態のストア（GameStateStore）の bool のキー。
        /// プレイ中に false から true に変わるとエンディングへ進む。
        /// 既定値は空で、その場合はプレイ中の状態の変化でエンディングへは進まない。
        /// 何をもってプレイ完了とするかは、使う側がこのキーで決める。
        /// キーは Assets/Data/state_keys.json の台帳から選ぶ。台帳に既定のキーは追加しない。
        NorvesLib::Core::Container::String EndingStateKey;
    };

    /// JSON から設定を読み、不正な項目には既定値を使う。ファイル全体を読めなければ false を返す。
    bool LoadGameFlowConfig(const NorvesLib::Core::Container::String& path, GameFlowConfig& out);

    /// GameApplicationHandler が値で持ち、各ゲームモードが参照で借りる。GameThread 専用。
    class GameSession
    {
    public:
        void SetStage(EGameFlowStage stage);
        EGameFlowStage GetStage() const;
        bool IsInFlow() const;
        bool IsPlaying() const;

        void SetSaveDirectory(const NorvesLib::Core::Container::String& directory);
        const NorvesLib::Core::Container::String& GetSaveDirectory() const;
        void SetCurrentSlot(uint32_t slot);
        uint32_t GetCurrentSlot() const;
        /// 書き込みの完了を待ち、保存内容を適用せずに今のスロットから再開できるか調べる。
        bool RefreshContinueAvailability(NorvesLib::Core::Save::SaveService& service,
                                         const NorvesLib::Core::Save::GameStateStore& store);
        bool IsContinueAvailable() const;

        /// 新しく始めるときに進行を初期化する関数を登録する。
        void SetNewGameReset(NorvesLib::Core::Delegate<void> reset);
        void BeginNewGame();
        /// 今のスロットの保存内容を適用できたら true を返す。
        bool BeginContinue(NorvesLib::Core::Save::SaveService& service);
        /// SaveService の受け取り先である GameApplicationHandler::ConsumeSavePayload が適用結果を知らせる。
        void NotifySavePayloadApplied(bool bApplied);

        bool HasStartedPlay() const;
        bool HasReachedEnding() const;
        void MarkEndingReached();

        /// プレイの完了を表すキーを設定する。空なら状態の監視を無効にする。
        void SetEndingStateKey(const NorvesLib::Core::Container::String& key);
        /// セーブ適用後の値を初期値とし、InGame の Enter から Leave までの間だけキーの変更を購読する。
        /// ポーズ中も購読を続け、false から true に変わった時点でエンディングを要求する。
        void BeginEndingWatch(NorvesLib::Core::Save::GameStateStore& store);
        /// InGame を離れるときやキーを差し替えるときに購読を解除する。
        void EndEndingWatch();
        /// プレイ側が進行の完了を伝える入口。InGame の次の更新でエンディングへ進む。
        void RequestEnding();
        /// エンディングの要求があれば、受け取ってフラグを下ろし true を返す。
        bool ConsumeEndingRequest();

        void SetPendingConfirm(EGameFlowConfirm kind);
        EGameFlowConfirm GetPendingConfirm() const;
        /// 確認画面が重ならないよう、ConfirmQuit の RequestPush から Enter までの間だけ true にする。
        void SetConfirmPushPending(bool bPending);
        bool IsConfirmPushPending() const;

    private:
        void OnWatchedStateChanged(NorvesLib::Core::Identity key);

        EGameFlowStage m_Stage = EGameFlowStage::None;
        NorvesLib::Core::Container::String m_SaveDirectory;
        uint32_t m_CurrentSlot = 0;
        bool m_bContinueAvailable = false;
        bool m_bSavePayloadApplied = false;
        NorvesLib::Core::Delegate<void> m_NewGameReset;
        bool m_bStartedPlay = false;
        bool m_bReachedEnding = false;
        bool m_bEndingRequested = false;
        NorvesLib::Core::Identity m_EndingStateKey;
        NorvesLib::Core::Save::GameStateStore* m_pWatchedStore = nullptr;
        bool m_bPreviousEndingState = false;
        bool m_bEndingStateKeyWarned = false;
        EGameFlowConfirm m_PendingConfirm = EGameFlowConfirm::QuitGame;
        bool m_bConfirmPushPending = false;
    };
} // namespace Game::Session
