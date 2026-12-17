// ゲームの進行設定を読み込み、モードをまたぐ進行状況と再開の可否を管理する。
#include "Session/GameSession.h"

#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Save/SaveService.h"
#include "Core/Public/Save/SaveSlotStore.h"
#include "Core/Public/Text/JsonDocument.h"
#include "Scenes/SceneCatalog.h"
#include <utility>

namespace Game::Session
{
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Save::SaveLoadStatus;
    using NorvesLib::Core::Save::SaveService;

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

    bool GameSession::RefreshContinueAvailability(SaveService& service)
    {
        if (m_SaveDirectory.empty())
        {
            m_bContinueAvailable = false;
            return false;
        }

        service.FlushAndWait();
        NorvesLib::Core::Save::SaveSlotStore store(m_SaveDirectory);
        m_bContinueAvailable = store.LoadSlot(m_CurrentSlot).Status == SaveLoadStatus::Loaded;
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
        const auto result = service.Load(m_CurrentSlot);
        if (result.Status != SaveLoadStatus::Loaded)
        {
            m_bContinueAvailable = false;
            LOG_WARNING("GAME_FLOW slot=%u ゲームを再開できませんでした。%s", m_CurrentSlot, result.Message.c_str());
            return false;
        }

        m_bStartedPlay = true;
        return true;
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
