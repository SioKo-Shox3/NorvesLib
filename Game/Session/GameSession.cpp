// ゲームの進行設定を読み込み、モードをまたぐ進行状況と再開の可否を管理する。
#include "Session/GameSession.h"

#include "Core/Public/Container/Map.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Save/GameStateStore.h"
#include "Core/Public/Save/SaveService.h"
#include "Core/Public/Save/SaveSlotStore.h"
#include "Core/Public/Text/JsonDocument.h"
#include "Gameplay/Progression/ProgressionState.h"
#include "Save/ProgressSaveData.h"
#include "Save/ProgressionSaveBridge.h"
#include "Scenes/SceneCatalog.h"
#include <utility>

namespace Game::Session
{
    using NorvesLib::Core::Container::Span;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Save::GameStateStore;
    using NorvesLib::Core::Save::SaveLoadStatus;
    using NorvesLib::Core::Save::SaveService;

    bool CanApplyProgressSaveData(const Game::Save::ProgressSaveData& data, const GameStateStore& store)
    {
        using NorvesLib::Core::Save::GameStateEntry;
        using NorvesLib::Core::Save::GameStateValueType;

        NorvesLib::Modules::Gameplay::ProgressionState probe;
        if (!Game::Save::ApplyProgression(data, probe))
        {
            return false;
        }

        NorvesLib::Core::Container::VariableArray<GameStateEntry> entries;
        store.CollectPersistent(entries);
        NorvesLib::Core::Container::Map<String, GameStateValueType> persistentTypes;
        for (auto& entry : entries)
        {
            persistentTypes.emplace(std::move(entry.Name), entry.Type);
        }

        const auto canApplyValues = [&persistentTypes](const auto& values, GameStateValueType type)
        {
            for (const auto& entry : values)
            {
                const auto& name = entry.first;
                const auto found = persistentTypes.find(name);
                if (found == persistentTypes.end() || found->second != type)
                {
                    LOG_WARNING("GAME_FLOW key=%s 台帳の保存対象にないか、保存値の型が台帳と異なります", name.c_str());
                    return false;
                }
            }
            return true;
        };
        return canApplyValues(data.Progress.Flags, GameStateValueType::Bool) &&
               canApplyValues(data.Progress.Ints, GameStateValueType::Int64) &&
               canApplyValues(data.Progress.Reals, GameStateValueType::Double);
    }

    const char* GetGameFlowStageName(EGameFlowStage stage)
    {
        switch (stage)
        {
        case EGameFlowStage::None:
            return "none";
        case EGameFlowStage::Title:
            return "title";
        case EGameFlowStage::InGame:
            return "in_game";
        case EGameFlowStage::PauseMenu:
            return "pause_menu";
        case EGameFlowStage::ConfirmQuit:
            return "confirm_quit";
        case EGameFlowStage::Ending:
            return "ending";
        }
        return "none";
    }

    bool LoadGameFlowConfig(const String& path, GameFlowConfig& out)
    {
        using NorvesLib::Core::JsonDocument;

        out = GameFlowConfig{};
        NorvesLib::Core::Container::VariableArray<uint8_t> bytes;
        if (!NorvesLib::Core::Platform::ReadFileBytes(path, bytes).bSuccess || bytes.empty())
        {
            LOG_WARNING("GAME_FLOW path=%s 設定ファイルを読み込めないため既定値を使います", path.c_str());
            return false;
        }

        JsonDocument document;
        if (!JsonDocument::TryParseUtf8({bytes.data(), bytes.size()}, document) || !document.GetRoot().IsObject())
        {
            LOG_WARNING("GAME_FLOW path=%s 設定を JSON オブジェクトとして読めないため既定値を使います", path.c_str());
            return false;
        }

        const auto root = document.GetRoot();
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1)
        {
            LOG_WARNING("GAME_FLOW path=%s version が未指定または未対応のため、形式 1 として読みます", path.c_str());
        }

        const auto& scene = root.FindMember("inGameScene").AsString();
        if (!scene.empty() && scene.find('\0') == String::npos && Scenes::FindScene(scene.c_str()))
        {
            out.InGameScene = scene;
        }
        else
        {
            LOG_WARNING("GAME_FLOW path=%s inGameScene に有効なシーン ID がないため %s を使います",
                        path.c_str(), out.InGameScene.c_str());
        }

        const auto slot = root.FindMember("saveSlot");
        if (slot.IsIntegerLiteral() && slot.AsNumber() >= 0 && slot.AsNumber() <= UINT32_MAX)
        {
            out.SaveSlot = slot.AsUInt32();
        }
        else
        {
            LOG_WARNING("GAME_FLOW path=%s saveSlot に有効なスロット番号がないため %u を使います",
                        path.c_str(), out.SaveSlot);
        }

        const auto endingKey = root.FindMember("endingStateKey");
        if (endingKey.IsValid())
        {
            if (endingKey.IsString() && endingKey.AsString().find('\0') == String::npos)
            {
                out.EndingStateKey = endingKey.AsString();
            }
            else
            {
                LOG_WARNING("GAME_FLOW path=%s endingStateKey が文字列でないか NUL を含むため、状態によるエンディングへの移行を無効にします",
                            path.c_str());
            }
        }
        return true;
    }

    void GameSession::SetStage(EGameFlowStage stage)
    {
        if (m_Stage != stage)
        {
            m_Stage = stage;
            LOG_INFO("GAME_FLOW stage=%s", GetGameFlowStageName(stage));
        }
    }

    EGameFlowStage GameSession::GetStage() const
    {
        return m_Stage;
    }

    bool GameSession::IsInFlow() const
    {
        return m_Stage != EGameFlowStage::None;
    }

    bool GameSession::IsPlaying() const
    {
        return m_Stage == EGameFlowStage::InGame || m_Stage == EGameFlowStage::PauseMenu;
    }

    void GameSession::SetSaveDirectory(const String& directory)
    {
        if (m_SaveDirectory != directory)
        {
            m_SaveDirectory = directory;
            m_bContinueAvailable = false;
        }
    }

    const String& GameSession::GetSaveDirectory() const
    {
        return m_SaveDirectory;
    }

    void GameSession::SetCurrentSlot(uint32_t slot)
    {
        if (m_CurrentSlot != slot)
        {
            m_CurrentSlot = slot;
            m_bContinueAvailable = false;
        }
    }

    uint32_t GameSession::GetCurrentSlot() const
    {
        return m_CurrentSlot;
    }

    bool GameSession::RefreshContinueAvailability(SaveService& service, const GameStateStore& store)
    {
        if (m_SaveDirectory.empty())
        {
            m_bContinueAvailable = false;
            return false;
        }

        service.FlushAndWait();
        NorvesLib::Core::Save::SaveSlotStore slotStore(m_SaveDirectory);
        const auto result = slotStore.LoadSlot(m_CurrentSlot);
        if (result.Status != SaveLoadStatus::Loaded)
        {
            m_bContinueAvailable = false;
            return false;
        }

        Game::Save::ProgressSaveData progress;
        String error;
        m_bContinueAvailable = Game::Save::FromJson(Span<const uint8_t>(result.PayloadUtf8), progress, &error);
        if (!m_bContinueAvailable)
        {
            LOG_WARNING("GAME_FLOW slot=%u 進行データとして読めないため「つづきから」を表示しません。%s",
                        m_CurrentSlot, error.c_str());
        }
        else if (!CanApplyProgressSaveData(progress, store))
        {
            m_bContinueAvailable = false;
            LOG_WARNING("GAME_FLOW slot=%u 撃破状態か保存値を適用できないため「つづきから」を表示しません", m_CurrentSlot);
        }
        return m_bContinueAvailable;
    }

    bool GameSession::IsContinueAvailable() const
    {
        return m_bContinueAvailable;
    }

    void GameSession::SetNewGameReset(NorvesLib::Core::Delegate<void> reset)
    {
        m_NewGameReset = std::move(reset);
    }

    void GameSession::BeginNewGame()
    {
        m_bStartedPlay = true;
        m_bReachedEnding = false;
        m_bEndingRequested = false;
        m_NewGameReset.InvokeIfBound();
    }

    bool GameSession::BeginContinue(SaveService& service)
    {
        m_bSavePayloadApplied = false;
        const auto result = service.Load(m_CurrentSlot);
        if (result.Status != SaveLoadStatus::Loaded)
        {
            m_bContinueAvailable = false;
            LOG_WARNING("GAME_FLOW slot=%u ゲームを再開できませんでした。%s", m_CurrentSlot, result.Message.c_str());
            return false;
        }

        if (!m_bSavePayloadApplied)
        {
            m_bContinueAvailable = false;
            LOG_WARNING("GAME_FLOW slot=%u セーブの内容を適用できなかったため再開しません", m_CurrentSlot);
            return false;
        }

        m_bStartedPlay = true;
        m_bReachedEnding = false;
        m_bEndingRequested = false;
        return true;
    }

    void GameSession::NotifySavePayloadApplied(bool bApplied)
    {
        m_bSavePayloadApplied = bApplied;
    }

    bool GameSession::HasStartedPlay() const
    {
        return m_bStartedPlay;
    }

    bool GameSession::HasReachedEnding() const
    {
        return m_bReachedEnding;
    }

    void GameSession::MarkEndingReached()
    {
        m_bReachedEnding = true;
    }

    void GameSession::SetEndingStateKey(const String& key)
    {
        const NorvesLib::Core::Identity id(key.c_str());
        if (m_EndingStateKey != id)
        {
            EndEndingWatch();
            m_EndingStateKey = id;
            m_bEndingStateKeyWarned = false;
        }
    }

    void GameSession::BeginEndingWatch(GameStateStore& store)
    {
        EndEndingWatch();
        if (!m_EndingStateKey.IsValid())
        {
            return;
        }
        if (!store.TryGetBool(m_EndingStateKey, m_bPreviousEndingState))
        {
            if (!m_bEndingStateKeyWarned)
            {
                LOG_WARNING("GAME_FLOW key=%s エンディングのキーが台帳にないか、bool ではありません",
                            m_EndingStateKey.ToString().c_str());
                m_bEndingStateKeyWarned = true;
            }
            return;
        }

        store.OnValueChanged().Add(this, &GameSession::OnWatchedStateChanged);
        m_pWatchedStore = &store;
    }

    void GameSession::EndEndingWatch()
    {
        if (m_pWatchedStore)
        {
            m_pWatchedStore->OnValueChanged().Remove(this, &GameSession::OnWatchedStateChanged);
            m_pWatchedStore = nullptr;
        }
    }

    void GameSession::OnWatchedStateChanged(NorvesLib::Core::Identity key)
    {
        if (key != m_EndingStateKey)
        {
            return;
        }

        bool bCurrent = false;
        if (!m_pWatchedStore->TryGetBool(key, bCurrent))
        {
            return;
        }
        if (bCurrent && !m_bPreviousEndingState)
        {
            RequestEnding();
            LOG_INFO("GAME_FLOW action=ending_state key=%s", m_EndingStateKey.ToString().c_str());
        }
        m_bPreviousEndingState = bCurrent;
    }

    void GameSession::RequestEnding()
    {
        m_bEndingRequested = true;
    }

    bool GameSession::ConsumeEndingRequest()
    {
        return std::exchange(m_bEndingRequested, false);
    }

    void GameSession::SetPendingConfirm(EGameFlowConfirm kind)
    {
        m_PendingConfirm = kind;
    }

    EGameFlowConfirm GameSession::GetPendingConfirm() const
    {
        return m_PendingConfirm;
    }

    void GameSession::SetConfirmPushPending(bool bPending)
    {
        m_bConfirmPushPending = bPending;
    }

    bool GameSession::IsConfirmPushPending() const
    {
        return m_bConfirmPushPending;
    }
} // namespace Game::Session
