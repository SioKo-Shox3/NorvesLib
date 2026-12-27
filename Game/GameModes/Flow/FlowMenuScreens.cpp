// タイトルとポーズの上に画面を開き、戻る操作とロードの成功を受け取る。
#include "FlowMenuScreens.h"

#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/UI/UiScreenStack.h"
#include "Session/GameSession.h"

namespace Game::GameModes
{
    using NorvesLib::Core::UI::UiScreenStack;

    FlowMenuScreens::FlowMenuScreens(Session::GameSession& session, const FlowMenuServices& services)
        : m_Session(session)
        , m_Services(services)
    {
    }

    void FlowMenuScreens::Open(UiScreenStack& stack, EScreen screen)
    {
        if (IsOpen())
        {
            return;
        }

        switch (screen)
        {
        case EScreen::None:
            return;
        case EScreen::Save:
        case EScreen::Load:
            m_SaveLoad.SetConfig(m_Services.SaveLoad);
            m_SaveLoad.SetServices(&NorvesLib::Core::GEngine.GetSaveService(), &m_Session, m_Session.GetSaveDirectory());
            m_SaveLoad.SetMode(screen == EScreen::Save ? UI::SaveLoadScreen::EMode::Save : UI::SaveLoadScreen::EMode::Load);
            m_pOpenScreen = &m_SaveLoad;
            break;
        case EScreen::Settings:
            m_Settings.SetInputSettings(m_Services.InputSettings);
            m_pOpenScreen = &m_Settings;
            break;
        case EScreen::Credits:
            m_pOpenScreen = &m_Credits;
            break;
        }
        stack.RequestPush(*m_pOpenScreen);
    }

    void FlowMenuScreens::Tick(UiScreenStack& stack)
    {
        bool bBack = false;
        if (m_pOpenScreen == &m_SaveLoad)
        {
            const auto choice = m_SaveLoad.ConsumeChoice();
            if (choice == UI::SaveLoadScreen::EChoice::Loaded)
            {
                m_bLoaded = true;
            }
            bBack = choice == UI::SaveLoadScreen::EChoice::Back;
        }
        else if (m_pOpenScreen == &m_Settings)
        {
            bBack = m_Settings.ConsumeChoice() == UI::SettingsScreen::EChoice::Back;
        }
        else if (m_pOpenScreen == &m_Credits)
        {
            bBack = m_Credits.ConsumeChoice() == UI::CreditsScreen::EChoice::Back;
        }

        if (bBack)
        {
            stack.RequestRemove(*m_pOpenScreen);
            m_pOpenScreen = nullptr;
        }
    }

    bool FlowMenuScreens::ConsumeLoaded()
    {
        const bool bLoaded = m_bLoaded;
        m_bLoaded = false;
        return bLoaded;
    }

    void FlowMenuScreens::CloseNow(UiScreenStack& stack)
    {
        // ロード直後に終了確認が割り込んでも、復帰時にプレイを作り直せるようにする。
        if (m_pOpenScreen == &m_SaveLoad && m_SaveLoad.ConsumeChoice() == UI::SaveLoadScreen::EChoice::Loaded)
        {
            m_bLoaded = true;
        }

        // 「戻る」の削除要求がまだ反映されていない場合もあるため、所有する3画面をすべて外す。
        stack.RemoveNow(m_SaveLoad);
        stack.RemoveNow(m_Settings);
        stack.RemoveNow(m_Credits);
        m_pOpenScreen = nullptr;
    }
} // namespace Game::GameModes
