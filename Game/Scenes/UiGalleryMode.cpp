// 指定された UI 画面を格子の上に表示し、文字の焼き直しが済んだら準備完了を通知する。
#include "Scenes/UiGalleryMode.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/UI/UiDrawList.h"
#include "Core/Public/UI/UiScaleModel.h"
#include "Core/Public/UI/UiWidgets.h"
#include "Scenes/SceneCatalog.h"
#include "Scenes/SceneReadiness.h"

namespace Game::Scenes
{
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        template<typename Choice>
        void LogChoice(EUiGalleryScreen screen, Choice choice)
        {
            if (choice != Choice::None)
            {
                LOG_INFO_F("UI_GALLERY_CHOICE screen=%s choice=%u", UiGalleryScreenName(screen),
                           static_cast<unsigned>(choice));
            }
        }
    } // namespace

    void UiGalleryMode::BackgroundScreen::OnTick(const UiScreenTickContext& context)
    {
        const auto& widgets = context.Widgets;
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Hud);

        const auto viewport = widgets.Scale.GetViewportRect();
        DrawPanel(widgets, viewport, {0.025f, 0.035f, 0.055f, 1.0f});
        const float spacing = widgets.Scale.DpToPx(64.0f);
        const NorvesLib::Math::Vector4 lineColor{0.065f, 0.085f, 0.12f, 1.0f};
        for (float x = spacing; x < viewport.Width; x += spacing)
        {
            DrawPanel(widgets, {UiScaleModel::SnapPx(x), 0.0f, 1.0f, viewport.Height}, lineColor);
        }
        for (float y = spacing; y < viewport.Height; y += spacing)
        {
            DrawPanel(widgets, {0.0f, UiScaleModel::SnapPx(y), viewport.Width, 1.0f}, lineColor);
        }
        widgets.DrawList.SetLayer(previousLayer);
    }

    UiGalleryMode::UiGalleryMode(const UiGalleryOptions& options, const UiGalleryServices& services)
        : m_Options(options)
        , m_Services(services)
    {
    }

    UiScreen* UiGalleryMode::PrepareScreen()
    {
        switch (m_Options.Screen)
        {
        case EUiGalleryScreen::Title:
            m_Title.SetContinueEnabled(true);
            return &m_Title;
        case EUiGalleryScreen::Pause:
            m_Pause.SetShowLauncherItem(true);
            return &m_Pause;
        case EUiGalleryScreen::Settings:
            m_Settings.SetInputSettings(m_Services.InputSettings);
            return &m_Settings;
        case EUiGalleryScreen::Save:
            m_SaveLoad.SetServices(&NorvesLib::Core::GEngine.GetSaveService(), m_Services.Session, m_Services.SaveDirectory);
            m_SaveLoad.SetMode(Game::UI::SaveLoadScreen::EMode::Save);
            return &m_SaveLoad;
        case EUiGalleryScreen::Credits:
            return &m_Credits;
        case EUiGalleryScreen::ConfirmQuit:
            m_ConfirmQuit.SetBody(Game::UI::ConfirmQuitScreen::EBody::QuitGame);
            return &m_ConfirmQuit;
        case EUiGalleryScreen::Ending:
            return &m_Ending;
        case EUiGalleryScreen::Map:
            return &m_Map;
        }
        return nullptr;
    }

    GameModeEnterResult UiGalleryMode::Enter(GameModeContext& ctx)
    {
        BeginSceneAssembly(ctx.EngineRef);
        m_StableFrames = 0;
        auto& ui = ctx.EngineRef.GetUiSystem();
        m_PreviousUserScale = ui.GetScaleModel().GetUserScale();
        if (m_Options.bScaleSpecified)
        {
            ui.SetUserScale(m_Options.UiScale);
        }

        auto& stack = ui.GetScreenStack();
        stack.RequestPush(m_Background);
        m_pScreen = PrepareScreen();
        if (m_pScreen)
        {
            stack.RequestPush(*m_pScreen);
        }
        else
        {
            LOG_ERROR_F("UI_GALLERY_SCREEN_UNAVAILABLE screen=%s", UiGalleryScreenName(m_Options.Screen));
        }
        LOG_INFO_F("UI_GALLERY screen=%s scale=%g", UiGalleryScreenName(m_Options.Screen),
                   ui.GetScaleModel().GetUserScale());
        return GameModeEnterResult::Succeeded;
    }

    void UiGalleryMode::Tick(GameModeContext& ctx, float)
    {
        // 選択は記録するだけにして、終了やロードの選択後も同じ画面を表示する。
        LogChoice(EUiGalleryScreen::Title, m_Title.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Pause, m_Pause.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Settings, m_Settings.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Save, m_SaveLoad.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Credits, m_Credits.ConsumeChoice());
        LogChoice(EUiGalleryScreen::ConfirmQuit, m_ConfirmQuit.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Ending, m_Ending.ConsumeChoice());
        LogChoice(EUiGalleryScreen::Map, m_Map.ConsumeChoice());

        // 背景と選んだ画面が両方とも積まれ、文字の焼き直し待ちがないフレームを連続で数える。
        // 準備完了後に設定画面で倍率を変えても、入場の通知は繰り返さない。
        constexpr uint32_t kRequiredStableFrames = 10;
        if (m_StableFrames < kRequiredStableFrames)
        {
            auto& ui = ctx.EngineRef.GetUiSystem();
            const auto& stack = ui.GetScreenStack();
            const bool bVisible = m_pScreen != nullptr && stack.Contains(m_Background) && stack.Contains(*m_pScreen);
            m_StableFrames = bVisible && !ui.GetFontService().IsRebuildPending() ? m_StableFrames + 1 : 0;
        }
        UpdateSceneAssembly(ctx.EngineRef, kUiGallerySceneId, m_StableFrames == kRequiredStableFrames);
    }

    void UiGalleryMode::Leave(GameModeContext& ctx, GameModeExitReason)
    {
        auto& ui = ctx.EngineRef.GetUiSystem();
        auto& stack = ui.GetScreenStack();
        if (m_pScreen)
        {
            stack.RemoveNow(*m_pScreen);
            m_pScreen = nullptr;
        }
        stack.RemoveNow(m_Background);
        ui.SetUserScale(m_PreviousUserScale);
        EndSceneAssembly(ctx.EngineRef);
    }
} // namespace Game::Scenes

#endif
