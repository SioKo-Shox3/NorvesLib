// 音量、表示、言語、操作の割り当てとアクセシビリティを変更できる一覧を描く。
#include "SettingsScreen.h"
#include "InputBindingText.h"
#include "MenuScreenLayout.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Save/SettingsStore.h"
#include "Text/StringTable.h"
#include "UI/UiDrawList.h"
#include "UI/UiSystem.h"
#include <algorithm>
#include <cstdio>
#include <iterator>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        constexpr auto kScreen = EMenuScreen::Settings;
        constexpr UiWidgetId kScrollId = MakeMenuId(kScreen, 1);
        constexpr UiSliderRange kVolumeRange{0.0f, 1.0f, 0.05f};
        constexpr UiSliderRange kScaleRange{kUiScaleMin, kUiScaleMax, 0.1f};

        struct AccessibilityRow
        {
            ESettingsAccessibility Field;
            Identity LabelKey;
            UiSliderRange Range;
        };

        constexpr AccessibilityRow kAccessibilityRows[] = {
            {ESettingsAccessibility::MotionBlur, "settings.accessibility.motion_blur"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::FilmGrain, "settings.accessibility.film_grain"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::Bloom, "settings.accessibility.bloom"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::Vignette, "settings.accessibility.vignette"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::FlashReduction, "settings.accessibility.flash_reduction"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::Contrast, "settings.accessibility.contrast"_id, {0.5f, 2.0f, 0.05f}},
            {ESettingsAccessibility::ColorVisionStrength, "settings.accessibility.color_vision_strength"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::Fov, "settings.accessibility.fov"_id, {0.75f, 1.5f, 0.05f}},
            {ESettingsAccessibility::CameraShake, "settings.accessibility.camera_shake"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::SpeedEffects, "settings.accessibility.speed_effects"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::OutlineStrength, "settings.accessibility.outline_strength"_id, {0.0f, 1.0f, 0.1f}},
            {ESettingsAccessibility::OutlineWidth, "settings.accessibility.outline_width"_id, {1.0f, 8.0f, 1.0f}},
        };

        Identity HdrModeLabel(Engine::DisplayHdrMode mode)
        {
            switch (mode)
            {
            case Engine::DisplayHdrMode::Auto: return "settings.hdr.auto"_id;
            case Engine::DisplayHdrMode::On: return "settings.hdr.on"_id;
            default: return "settings.hdr.off"_id;
            }
        }

        Container::AnsiString PaperWhiteLabel(const StringTable& strings, float setting, float autoNits)
        {
            const bool bAuto = setting == 0.0f;
            char number[16];
            std::snprintf(number, sizeof(number), "%.0f", bAuto ? autoNits : setting);
            const TextFormatArg args[]{{{}, number}};
            return strings.Format(bAuto ? "settings.hdr.white.auto"_id : "settings.hdr.white.nits"_id, args);
        }

        Identity OutlineModeLabelKey(Rendering::AccessibilityOutlineMode mode)
        {
            using Mode = Rendering::AccessibilityOutlineMode;
            switch (mode)
            {
            case Mode::Subtle:
                return "settings.accessibility.outline.subtle"_id;
            case Mode::Strong:
                return "settings.accessibility.outline.strong"_id;
            default:
                return "settings.accessibility.outline.off"_id;
            }
        }

        UiRect RightColumn(const UiRect& box, bool bWide = false)
        {
            const float left = UiScaleModel::SnapPx(box.X + box.Width * (bWide ? 0.32f : 0.5f));
            return UiRect::FromEdges(left, box.Y, box.Right(), box.Bottom());
        }
    } // namespace

    SettingsScreen::SettingsScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void SettingsScreen::SetInputSettings(Game::Input::GameInputSettings* settings)
    {
        m_InputSettings = settings;
    }

    void SettingsScreen::SetAccessibilityRows(Container::Span<const SettingsExtraRow> rows)
    {
        m_ExtraRows = rows;
    }

    SettingsScreen::EChoice SettingsScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void SettingsScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
        m_bCancelCapture = false;
        m_bCancelCalibration = false;
        m_FocusRowId = kInvalidUiWidgetId;
        m_Scroll = {};
        m_Error = {};
        auto& engine = *Engine::GEngine;
        m_Model.Attach(m_InputSettings ? m_InputSettings->GetUserSettings() : nullptr,
                       engine.GetUiSystem(), engine.GetStringTable());
        m_Display.Attach(m_InputSettings ? m_InputSettings->GetUserSettings() : nullptr);
        if (m_InputSettings)
        {
            m_Rebind.Attach(*m_InputSettings);
        }
    }

    void SettingsScreen::OnLeave()
    {
        if (m_Display.IsCalibratingHdr())
        {
            EndCalibration(false);
        }
        m_Rebind.Detach();
        if (!SaveSettings())
        {
            NORVES_LOG_WARNING("SettingsScreen", "設定画面を閉じるときに設定を保存できませんでした。");
        }
        m_Model.Detach();
        m_Display.Detach();
    }

    bool SettingsScreen::SaveSettings()
    {
        m_Display.Flush();
        if (!m_Model.IsDirty() && !m_Display.IsDirty())
        {
            return true;
        }
        // 音量と表示の変更は同じ保存先に入っているので、1 回だけ書き出す(2 回書くと変更前の控えが残らない)。
        auto* store = m_InputSettings ? m_InputSettings->GetUserSettings() : nullptr;
        if (!store || !store->Save().bSuccess)
        {
            return false;
        }
        m_Model.MarkSaved();
        m_Display.MarkSaved();
        return true;
    }

    void SettingsScreen::Back()
    {
        if (m_Choice == EChoice::None)
        {
            if (!SaveSettings())
            {
                m_Error = "settings.save_failed"_id;
                NORVES_LOG_WARNING("SettingsScreen", "戻るときに設定を保存できませんでした。");
            }
            m_Choice = EChoice::Back;
        }
    }

    void SettingsScreen::EndCalibration(bool bCommit)
    {
        m_Calibration.End(m_Display, bCommit);
        m_bCancelCalibration = false;
        m_bNeedsInitialFocus = true;
        if (bCommit && !SaveSettings())
        {
            m_Error = "settings.save_failed"_id;
            NORVES_LOG_WARNING("SettingsScreen", "HDR の調整結果を保存できませんでした。");
        }
    }

    bool SettingsScreen::OnAction(UiAction action)
    {
        if (Engine::GEngine->GetUiSystem().GetScreenStack().GetTop() != this)
        {
            return false;
        }
        if (m_Display.IsCalibratingHdr())
        {
            if (action == UiAction::Cancel)
            {
                m_bCancelCalibration = true;
            }
            return true;
        }
        if (m_Rebind.IsCapturing())
        {
            // 同じフレームに届くほかの入力も、待ち受けを終えるまでここで受け止める。
            if (action == UiAction::Cancel)
            {
                m_bCancelCapture = true;
            }
            return true;
        }
        if (action != UiAction::Cancel)
        {
            return false;
        }
        Back();
        return true;
    }

    void SettingsScreen::BuildRows(bool bEnabled)
    {
        m_Rows.clear();
        m_EnabledIds.clear();
        size_t previous = 0;
        const auto add = [&](ERow kind, Identity key, bool bAvailable = false, size_t index = 0)
        {
            // 一覧の先頭はスクロール用に空け、戻るボタンの番号は使わない。
            const size_t slot = m_Rows.size() + 2;
            if (slot >= kMenuBackSlot)
            {
                return;
            }
            const auto id = MakeMenuId(kScreen, static_cast<uint32_t>(slot));
            auto& row = m_Rows.emplace_back(Row{kind, key, index, {.Id = id, .bEnabled = bEnabled && bAvailable}});
            if (row.Control.bEnabled)
            {
                if (!m_EnabledIds.empty())
                {
                    row.Control.NavUp = m_EnabledIds.back();
                    m_Rows[previous].Control.NavDown = id;
                }
                row.Control.NavDown = MakeMenuId(kScreen, kMenuBackSlot);
                previous = m_Rows.size() - 1;
                m_EnabledIds.push_back(id);
            }
        };

        const bool bStore = m_Model.HasStore();
        add(ERow::Heading, "settings.tab.audio"_id);
        add(ERow::Volume, "settings.volume.master"_id, bStore, static_cast<size_t>(ESettingsVolume::Master));
        add(ERow::Volume, "settings.volume.sfx"_id, bStore, static_cast<size_t>(ESettingsVolume::Effect));
        add(ERow::Volume, "settings.volume.ambience"_id, bStore, static_cast<size_t>(ESettingsVolume::Ambience));
        add(ERow::Heading, "settings.tab.graphics"_id);
        add(ERow::Scale, "settings.ui_scale"_id, true);
        const bool bDisplay = m_Display.IsAvailable();
        add(ERow::Borderless, "settings.fullscreen"_id, bDisplay);
        add(ERow::Monitor, "settings.monitor"_id, bDisplay);
        add(ERow::Resolution, "settings.resolution"_id, bDisplay && m_Display.CanChangeResolution());
        add(ERow::VSync, "settings.vsync"_id, bDisplay);
        add(ERow::FrameLimit, "settings.frame_limit"_id, bDisplay);
        add(ERow::HdrMode, "settings.hdr"_id, m_Display.GetHdrStatus().bAvailable);
        add(ERow::PaperWhite, "settings.hdr.white"_id, m_Display.CanChangePaperWhite());
        add(ERow::HdrCalibration, "settings.hdr.calibration"_id, m_Display.CanCalibrateHdr());
        if (bEnabled && m_FocusRowId == m_Rows.back().Control.Id && !m_Rows.back().Control.bEnabled)
        {
            // HDR が切れて調整を選べないときは、その上で最後に選べる行へ戻す。
            m_FocusRowId = m_EnabledIds.back();
        }
        add(ERow::Heading, "settings.tab.language"_id);
        add(ERow::Language, "settings.language"_id, bStore);
        const auto entries = m_Rebind.GetEntries();
        if (!entries.empty())
        {
            add(ERow::Heading, "settings.tab.controls"_id);
            for (size_t i = 0; i < entries.size(); ++i)
            {
                add(ERow::Binding, entries[i].LabelKey, true, i);
            }
        }
        add(ERow::Heading, "settings.accessibility"_id);
        if (m_ExtraRows.empty())
        {
            for (size_t i = 0; i < std::size(kAccessibilityRows); ++i)
            {
                const auto& entry = kAccessibilityRows[i];
                if (entry.Field == ESettingsAccessibility::ColorVisionStrength)
                {
                    add(ERow::ColorVisionMode, "settings.accessibility.color_vision"_id, bStore);
                }
                if (entry.Field == ESettingsAccessibility::OutlineStrength)
                {
                    add(ERow::OutlineMode, "settings.accessibility.outline"_id, bStore);
                }
                add(ERow::Accessibility, entry.LabelKey, bStore, i);
            }
            add(ERow::OutlineOccluded, "settings.accessibility.outline_occluded"_id, bStore);
            add(ERow::PromptTheme, "settings.accessibility.prompt_theme"_id, bStore);
        }
        else
        {
            for (size_t i = 0; i < m_ExtraRows.size(); ++i)
            {
                const auto& extra = m_ExtraRows[i];
                add(ERow::Extra, extra.LabelKey, extra.Get.IsBound() && extra.Set.IsBound(), i);
            }
        }
    }

    void SettingsScreen::DrawRow(const UiScreenTickContext& context, const Row& row, const UiRect& box,
                                 float& uiScale, bool& bUiScaleChanged)
    {
        const auto& widgets = context.Widgets;
        auto& interaction = context.Interaction;
        const auto& strings = Engine::GEngine->GetStringTable();
        const auto& style = GetDefaultUiControlStyle();
        UiLabelParams label;
        label.VerticalAlign = 0.5f;
        label.MaxLines = 1;
        if (row.Kind == ERow::Heading)
        {
            label.ColorLinear = style.AccentColorLinear;
            DrawLabel(widgets, box, strings.Get(row.LabelKey), label);
            return;
        }

        auto control = row.Control;
        const bool bWaiting = m_Rebind.IsCapturing() && control.Id == m_FocusRowId;
        control.bEnabled = control.bEnabled && !m_Rebind.IsCapturing() && !m_Display.IsCalibratingHdr();
        const bool bExplainCalibration = row.Kind == ERow::HdrCalibration && !m_Display.CanCalibrateHdr();
        control.RectPx = RightColumn(box, bWaiting || bExplainCalibration);
        const float end = control.RectPx.X - widgets.Scale.DpToPx(12.0f);
        const auto name = UiRect::FromEdges(box.X, box.Y, end, box.Bottom());
        if (!control.bEnabled && !bWaiting)
        {
            label.ColorLinear = style.DisabledTextColorLinear;
        }
        DrawLabel(widgets, name, strings.Get(row.LabelKey), label);

        switch (row.Kind)
        {
        case ERow::Heading:
            break;
        case ERow::Volume:
        {
            const auto volume = static_cast<ESettingsVolume>(row.Index);
            float value = m_Model.GetVolume(volume);
            if (DrawSlider(widgets, interaction, control, kVolumeRange, value))
            {
                m_Model.SetVolume(volume, value);
            }
            break;
        }
        case ERow::Scale:
            if (DrawSlider(widgets, interaction, control, kScaleRange, uiScale))
            {
                bUiScaleChanged = true;
                // ポインタで拡大したときも、次の配置で倍率の行を窓の中に保つ。
                interaction.SetFocus(control.Id);
            }
            break;
        case ERow::Borderless:
        {
            bool value = m_Display.IsBorderless();
            if (DrawToggle(widgets, interaction, control, {}, value))
            {
                m_Display.SetBorderless(value);
            }
            break;
        }
        case ERow::Monitor:
        {
            char buffer[64];
            Container::AnsiStringView text;
            if (m_Display.GetMonitorCount() == 0)
            {
                text = strings.Get("settings.unavailable"_id);
            }
            else
            {
                const size_t index = m_Display.GetMonitorIndex();
                const auto rect = m_Display.GetMonitor(index).MonitorRect;
                std::snprintf(buffer, sizeof(buffer), "%zu: %d × %d", index + 1, rect.GetWidth(), rect.GetHeight());
                text = Container::AnsiStringView(buffer);
            }
            if (DrawButton(widgets, interaction, control, text))
            {
                m_Display.CycleMonitor(1);
            }
            break;
        }
        case ERow::Resolution:
        {
            const auto size = m_Display.GetResolution();
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%d × %d", size.Width, size.Height);
            if (DrawButton(widgets, interaction, control, Container::AnsiStringView(buffer)))
            {
                m_Display.CycleResolution(1);
            }
            break;
        }
        case ERow::VSync:
        {
            bool value = m_Display.GetVSync();
            if (DrawToggle(widgets, interaction, control, {}, value))
            {
                m_Display.SetVSync(value);
            }
            break;
        }
        case ERow::FrameLimit:
        {
            const auto limit = m_Display.GetFrameRateLimit();
            char buffer[16];
            Container::AnsiStringView text;
            if (limit == 0)
            {
                text = strings.Get("settings.frame_limit.unlimited"_id);
            }
            else
            {
                std::snprintf(buffer, sizeof(buffer), "%u fps", limit);
                text = Container::AnsiStringView(buffer);
            }
            if (DrawButton(widgets, interaction, control, text))
            {
                m_Display.CycleFrameRateLimit(1);
            }
            break;
        }
        case ERow::HdrMode:
        case ERow::PaperWhite:
        case ERow::HdrCalibration:
        {
            const bool bMode = row.Kind == ERow::HdrMode;
            const bool bCalibration = row.Kind == ERow::HdrCalibration;
            const auto status = m_Display.GetHdrStatus();
            const auto value = bCalibration ? Container::AnsiString(strings.Get("settings.hdr.calibration.open"_id))
                             : bMode ? Container::AnsiString(strings.Get(HdrModeLabel(m_Display.GetHdrMode())))
                             : PaperWhiteLabel(strings, m_Display.GetPaperWhiteNits(), status.AutoPaperWhiteNits);
            Identity reason;
            if (!status.bAvailable)
            {
                // 設定がオフなら、HDR の形式がなくても理由は SettingOff になる。
                reason = status.Reason == Engine::DisplayHdrReason::ImGui ? "settings.hdr.debug"_id
                                                                          : "settings.hdr.no_format"_id;
            }
            else if ((bMode || bCalibration) && status.Reason == Engine::DisplayHdrReason::OsHdrOff)
            {
                reason = "settings.hdr.os_off"_id;
            }
            else if (bCalibration && !status.bActive)
            {
                reason = "settings.hdr.calibration.off"_id;
            }

            bool bActivated;
            if (reason.IsValid())
            {
                // 通常のボタンは 1 行なので、理由があるときは値と案内を 2 行で重ねて描く。
                bActivated = DrawButton(widgets, interaction, control, {});
                const TextFormatArg args[]{{{}, value}};
                label.Style = "caption";
                label.Align = TextAlign::Center;
                label.MaxLines = 2;
                DrawLabel(widgets, control.RectPx, strings.Format(reason, args), label);
            }
            else
            {
                bActivated = DrawButton(widgets, interaction, control, value);
            }
            if (bActivated && bCalibration)
            {
                m_Calibration.Begin(m_Display);
                if (m_Display.IsCalibratingHdr())
                {
                    m_Error = {};
                    m_FocusRowId = control.Id;
                }
            }
            else if (bActivated && bMode)
            {
                m_Display.CycleHdrMode(1);
            }
            else if (bActivated)
            {
                m_Display.CyclePaperWhite(1);
            }
            break;
        }
        case ERow::Language:
        {
            const auto key = m_Model.GetLanguageLabelKey();
            if (DrawButton(widgets, interaction, control, strings.Get(key.IsValid() ? key : "settings.unavailable"_id)))
            {
                m_Model.CycleLanguage(1);
            }
            break;
        }
        case ERow::Binding:
        {
            if (bWaiting)
            {
                // 待ち受けの案内は右側を広げ、狭い画面でも取り消し方まで見せる。
                DrawButton(widgets, interaction, control, {});
                label.Style = "caption";
                label.Align = TextAlign::Center;
                label.ColorLinear = style.AccentColorLinear;
                label.MaxLines = 2;
                DrawLabel(widgets, control.RectPx, strings.Get("settings.rebind.waiting"_id), label);
                break;
            }
            const auto& entry = m_Rebind.GetEntries()[row.Index];
            const auto text = entry.bAssigned ? FormatInputBindingText(strings, entry.Binding)
                                              : Container::AnsiString(strings.Get("input.unassigned"_id));
            if (DrawButton(widgets, interaction, control, text))
            {
                if (m_Rebind.Begin(row.Index))
                {
                    m_Error = {};
                    m_FocusRowId = control.Id;
                    interaction.SetFocus(control.Id);
                }
                else
                {
                    m_Error = "settings.rebind.failed"_id;
                }
            }
            break;
        }
        case ERow::ColorVisionMode:
            if (DrawButton(widgets, interaction, control, strings.Get(m_Model.GetColorVisionModeLabelKey())))
            {
                m_Model.CycleColorVisionMode();
            }
            break;
        case ERow::Accessibility:
        {
            const auto& entry = kAccessibilityRows[row.Index];
            float value = m_Model.GetAccessibility(entry.Field);
            if (DrawSlider(widgets, interaction, control, entry.Range, value))
            {
                m_Model.SetAccessibility(entry.Field, value);
            }
            break;
        }
        case ERow::OutlineMode:
            if (DrawButton(widgets, interaction, control, strings.Get(OutlineModeLabelKey(m_Model.GetOutlineMode()))))
            {
                m_Model.CycleOutlineMode(1);
            }
            break;
        case ERow::OutlineOccluded:
        {
            bool bVisible = m_Model.GetOutlineOccludedVisible();
            if (DrawToggle(widgets, interaction, control, {}, bVisible))
            {
                m_Model.SetOutlineOccludedVisible(bVisible);
            }
            break;
        }
        case ERow::PromptTheme:
        {
            const auto key = m_Model.GetPromptTheme() == Game::Settings::EPromptTheme::HighContrast
                                 ? "settings.accessibility.prompt_theme.high_contrast"_id
                                 : "settings.accessibility.prompt_theme.default"_id;
            if (DrawButton(widgets, interaction, control, strings.Get(key)))
            {
                m_Model.CyclePromptTheme();
            }
            break;
        }
        case ERow::Extra:
        {
            const auto& extra = m_ExtraRows[row.Index];
            float value = extra.Get.InvokeIfBound();
            if (DrawSlider(widgets, interaction, control, extra.Range, value))
            {
                extra.Set(value);
            }
            break;
        }
        }
    }

    void SettingsScreen::OnTick(const UiScreenTickContext& context)
    {
        if (m_Display.IsCalibratingHdr() && (m_bCancelCalibration || !m_Display.CanCalibrateHdr()))
        {
            EndCalibration(false);
        }
        m_Display.Tick(context.RealDeltaSeconds);
        if (m_Display.IsCalibratingHdr())
        {
            if (m_Display.CanCalibrateHdr())
            {
                const auto result = m_Calibration.Draw(context, m_Display);
                if (result != HdrCalibrationPanel::Result::None)
                {
                    EndCalibration(result == HdrCalibrationPanel::Result::Commit);
                }
                return;
            }
            EndCalibration(false);
        }
        const bool bWasCapturing = m_Rebind.IsCapturing();
        if (m_bCancelCapture)
        {
            m_Rebind.Cancel();
            m_bCancelCapture = false;
        }
        if (m_Rebind.Tick() == ERebindTickResult::Failed)
        {
            m_Error = "settings.rebind.failed"_id;
        }

        const auto& widgets = context.Widgets;
        auto& interaction = context.Interaction;
        const auto frame = DrawMenuFrame(context, kScreen, "settings.title"_id, false);
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);

        // 割り当てに使った入力で別の部品を動かさないよう、終了したフレームも操作を止める。
        const bool bEnabled = context.bIsTop && !bWasCapturing && m_Choice == EChoice::None;
        BuildRows(bEnabled);
        if (bWasCapturing)
        {
            if (context.bIsTop)
            {
                interaction.SetFocus(m_FocusRowId);
            }
            m_bNeedsInitialFocus = true;
        }
        else if (bEnabled)
        {
            SetMenuInitialFocus(context, m_EnabledIds, m_FocusRowId, m_bNeedsInitialFocus);
            m_FocusRowId = kInvalidUiWidgetId;
        }

        // スクロールの窓は描画後に位置を更新する。倍率やフォーカスが変わった直後も
        // 選んだ行が見えるよう、描画に使う矩形から先にずらし量を求める。
        const bool bFollow = context.bIsTop && interaction.IsFocusFollowEnabled();
        auto rows = MakeMenuRows(widgets.Scale, frame.ViewPx);
        for (auto& row : m_Rows)
        {
            const auto box = rows.Next(kMenuRowHeightDp);
            row.Control.RectPx = box;
            if (bFollow && row.Control.Id == interaction.GetFocus())
            {
                const float bottom = box.Bottom() - frame.ViewPx.Height;
                m_Scroll.OffsetPx = std::clamp(m_Scroll.OffsetPx, std::min(bottom, box.Y), box.Y);
            }
        }
        const UiScrollListDesc list{
            .Id = bEnabled ? kScrollId : kInvalidUiWidgetId,
            .ViewRectPx = frame.ViewPx,
            .ContentHeightPx = UiScaleModel::SnapPx(rows.GetUsedMainPx()),
            .WheelStepPx = frame.RowHeightPx + frame.SpacingPx,
        };
        const float maxOffset = std::max(0.0f, list.ContentHeightPx - frame.ViewPx.Height);
        // 戻るに移ったら、最後の有効な行より後にある無効な行も見せる。
        m_Scroll.OffsetPx = bFollow && interaction.GetFocus() == frame.BackId
                                ? maxOffset : std::min(m_Scroll.OffsetPx, maxOffset);
        float uiScale = m_Model.GetUiScale();
        bool bUiScaleChanged = false;
        {
            UiScrollListScope scroll(widgets, interaction, list, m_Scroll);
            for (const auto& row : m_Rows)
            {
                DrawRow(context, row, scroll.ContentToScreen(row.Control.RectPx), uiScale, bUiScaleChanged);
            }
        }

        const auto& strings = Engine::GEngine->GetStringTable();
        const UiControlDesc back{
            .Id = frame.BackId,
            .RectPx = RightColumn(frame.FooterPx),
            .bEnabled = bEnabled && !m_Rebind.IsCapturing() && !m_Display.IsCalibratingHdr(),
            .NavUp = m_EnabledIds.empty() ? kInvalidUiWidgetId : m_EnabledIds.back(),
        };
        if (DrawButton(widgets, interaction, back, strings.Get("settings.back"_id)))
        {
            Back();
        }
        if (m_Error.IsValid())
        {
            const auto& footer = frame.FooterPx;
            const auto message = UiRect::FromEdges(footer.X, footer.Y, back.RectPx.X - frame.SpacingPx, footer.Bottom());
            UiLabelParams label;
            label.Style = "caption";
            label.VerticalAlign = 0.5f;
            label.MaxLines = 2;
            label.ColorLinear = {1.0f, 0.55f, 0.45f, 1.0f};
            DrawLabel(widgets, message, strings.Get(m_Error), label);
        }
        widgets.DrawList.SetLayer(previousLayer);

        // 同じフレームの途中で行の位置と文字の倍率が食い違わないよう、描き終えてから反映する。
        // 倍率のスライダーを動かしたときだけ保存する。
        if (bUiScaleChanged)
        {
            m_Model.SetUiScale(uiScale);
        }
    }
} // namespace Game::UI
