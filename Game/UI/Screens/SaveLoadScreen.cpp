// セーブとロードの一覧を描き、空きへの保存、上書きの確認、セッションへの読み込みを扱う。
#include "SaveLoadScreen.h"
#include "MenuScreenLayout.h"
#include "Engine/Engine.h"
#include "Text/StringTable.h"
#include "UI/UiDrawList.h"
#include <algorithm>
#include <cstdio>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        constexpr auto kScreen = EMenuScreen::SaveLoad;
        constexpr UiWidgetId kSaveId = MakeMenuId(kScreen, 1);
        constexpr UiWidgetId kLoadId = MakeMenuId(kScreen, 2);
        constexpr UiWidgetId kScrollId = MakeMenuId(kScreen, 3);
        constexpr uint32_t kFirstButton = 4;
        constexpr uint32_t kMaxSlots = kMenuBackSlot - kFirstButton;

        UiWidgetId SlotId(uint32_t slot)
        {
            // 連続する最大 kMaxSlots 件の中で、先頭番号やモードが変わっても同じ番号には同じ ID を使う。
            return MakeMenuId(kScreen, kFirstButton + slot % kMaxSlots);
        }

        Container::AnsiString SlotLabel(const StringTable& strings, const SaveSlotSummary& slot)
        {
            char number[16]{};
            std::snprintf(number, sizeof(number), "%llu", static_cast<unsigned long long>(slot.Slot) + 1);
            const TextFormatArg position[]{{{}, number}};
            auto label = strings.Format("save.slot"_id, position);
            label.append("    ");
            if (slot.State == ESaveSlotState::Used)
            {
                // 不正な経過時間を整数に変換しない。分は常に 2 桁にそろえる。
                const double seconds = slot.PlaySeconds;
                const uint64_t totalMinutes = seconds > 0 && seconds < static_cast<double>(UINT64_MAX)
                                                  ? static_cast<uint64_t>(seconds) / 60 : 0;
                char hours[24]{};
                char minutes[4]{};
                std::snprintf(hours, sizeof(hours), "%llu", static_cast<unsigned long long>(totalMinutes / 60));
                std::snprintf(minutes, sizeof(minutes), "%02u", static_cast<unsigned>(totalMinutes % 60));
                const TextFormatArg time[]{{"hours", hours}, {"minutes", minutes}};
                label.append(strings.Format("save.playtime"_id, time));
            }
            else
            {
                const auto key = slot.State == ESaveSlotState::Empty ? "save.empty"_id :
                                 slot.State == ESaveSlotState::NewerVersion ? "save.newer_version"_id :
                                 "save.unreadable"_id;
                const auto text = strings.Get(key);
                label.append(text.data(), text.size());
            }
            return label;
        }

        void DrawMessage(const UiWidgetContext& widgets, const UiRect& box, Identity key)
        {
            if (key.IsValid())
            {
                UiLabelParams label;
                label.Align = TextAlign::Center;
                label.VerticalAlign = 0.5f;
                label.MaxLines = 1;
                DrawLabel(widgets, box, Engine::GEngine->GetStringTable().Get(key), label);
            }
        }
    } // namespace

    SaveLoadScreen::SaveLoadScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void SaveLoadScreen::SetConfig(const SaveLoadScreenConfig& config)
    {
        m_Config = config;
        m_Config.SlotCount = std::min(m_Config.SlotCount, kMaxSlots);
        if (!m_Config.bManualSaveAllowed)
        {
            m_Mode = EMode::Load;
        }
        ResetList();
    }

    void SaveLoadScreen::SetServices(NorvesLib::Core::Save::SaveService* service, Game::Session::GameSession* session,
                                     const Container::String& saveDirectory)
    {
        m_Service = service;
        m_Session = session;
        m_SaveDirectory = saveDirectory;
        if (m_bEntered)
        {
            AttachServices();
        }
    }

    void SaveLoadScreen::SetMode(EMode mode)
    {
        const auto next = m_Config.bManualSaveAllowed ? mode : EMode::Load;
        if (m_Mode != next)
        {
            m_Mode = next;
            ResetList();
        }
    }

    SaveLoadScreen::EChoice SaveLoadScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void SaveLoadScreen::OnEnter()
    {
        m_bEntered = true;
        m_Choice = EChoice::None;
        AttachServices();
    }

    void SaveLoadScreen::AttachServices()
    {
        if (m_Service)
        {
            m_Controller.Attach(*m_Service, m_Session, m_SaveDirectory);
        }
        else
        {
            m_Controller.Detach();
        }
        ResetList();
        UpdateSlots();
    }

    void SaveLoadScreen::OnLeave()
    {
        m_Controller.Detach();
        m_bEntered = false;
    }

    void SaveLoadScreen::ResetList()
    {
        m_Slots.clear();
        m_Scroll = {};
        m_Status = {};
        m_SelectedSlot = m_Config.FirstSlot;
        m_bHasDirectory = m_Service && !m_SaveDirectory.empty();
        m_bNeedsRefresh = true;
        m_bNeedsInitialFocus = true;
        m_bConfirming = false;
    }

    void SaveLoadScreen::UpdateSlots()
    {
        m_Controller.Tick();
        const auto state = m_Controller.GetSaveState();
        if (state == ESaveRequestState::Saved || state == ESaveRequestState::Failed)
        {
            m_Status = state == ESaveRequestState::Saved ? "save.saved"_id : "save.failed"_id;
            m_Controller.AcknowledgeSaveResult();
            m_bNeedsRefresh = true;
        }

        // 自動保存も含め、書き込みと完了通知が済んでから一度だけ読み直す。
        if (m_Controller.IsBusy() || state == ESaveRequestState::Saving)
        {
            m_bNeedsRefresh = true;
            return;
        }
        if (m_bNeedsRefresh)
        {
            m_bHasDirectory = m_Controller.ReadSummaries(m_Config.FirstSlot, m_Config.SlotCount, m_Slots);
            m_bNeedsRefresh = false;
            if (!m_bConfirming)
            {
                m_bNeedsInitialFocus = true;
            }
        }
    }

    void SaveLoadScreen::ApplySelection()
    {
        if (m_Mode == EMode::Save)
        {
            m_Status = m_Controller.RequestSave(m_SelectedSlot) ? "save.saving"_id : "save.failed"_id;
        }
        else
        {
            // 確認中に別の保存が完了し、一覧が更新された場合も使用中のスロットだけを読む。
            const auto index = m_SelectedSlot - m_Config.FirstSlot;
            if (index < m_Slots.size() && m_Slots[index].State == ESaveSlotState::Used &&
                m_Controller.Load(m_SelectedSlot))
            {
                m_Status = "save.loaded"_id;
                m_Choice = EChoice::Loaded;
            }
            else
            {
                m_Status = "save.load_failed"_id;
            }
        }
    }

    const SaveSlotSummary* SaveLoadScreen::DrawSlots(const UiScreenTickContext& context, const UiScrollListDesc& list)
    {
        const auto& widgets = context.Widgets;
        auto& interaction = context.Interaction;
        const auto& strings = Engine::GEngine->GetStringTable();
        const SaveSlotSummary* selected = nullptr;
        // フォーカスを戻すフレームから選択行を窓の中に収める。
        if (context.bIsTop && interaction.IsFocusFollowEnabled())
        {
            for (const auto& button : m_Buttons)
            {
                if (button.Id == interaction.GetFocus())
                {
                    const auto& box = button.RectPx;
                    const float bottom = box.Bottom() - list.ViewRectPx.Height;
                    m_Scroll.OffsetPx = std::clamp(m_Scroll.OffsetPx, std::min(bottom, box.Y), box.Y);
                    break;
                }
            }
        }
        m_Scroll.OffsetPx = std::min(m_Scroll.OffsetPx, std::max(0.0f, list.ContentHeightPx - list.ViewRectPx.Height));
        UiScrollListScope scroll(widgets, interaction, list, m_Scroll);
        for (size_t i = 0; i < m_Slots.size(); ++i)
        {
            auto button = m_Buttons[i];
            button.RectPx = scroll.ContentToScreen(button.RectPx);
            const auto& slot = m_Slots[i];
            if (DrawButton(widgets, interaction, button, SlotLabel(strings, slot)) && !selected)
            {
                selected = &slot;
            }
        }
        return selected;
    }

    void SaveLoadScreen::DrawList(const UiScreenTickContext& context, MenuFrame frame)
    {
        const auto& widgets = context.Widgets;
        auto& interaction = context.Interaction;
        const auto& strings = Engine::GEngine->GetStringTable();
        const bool bSave = m_Mode == EMode::Save;
        const bool bBusy = m_Controller.IsBusy() || m_Controller.GetSaveState() == ESaveRequestState::Saving;
        const bool bEnabled = context.bIsTop && !bBusy && m_bHasDirectory && m_Choice == EChoice::None;
        const bool bCanSave = bEnabled && m_Config.bManualSaveAllowed;
        const bool bCanLoad = bEnabled && m_Controller.CanLoad();
        const UiWidgetId saveId = bCanSave ? kSaveId : kInvalidUiWidgetId;
        const UiWidgetId loadId = bCanLoad ? kLoadId : kInvalidUiWidgetId;
        const UiWidgetId modeId = bSave || !bCanLoad ? saveId : loadId;

        // 最小の画面でも、切り替えの下に 52dp の行を 12dp 間隔で 3 行置ける。
        auto layout = MakeVStack(widgets.Scale, frame.ViewPx, {.SpacingDp = 12.0f});
        const auto modes = layout.Next(kMenuRowHeightDp);
        const auto view = layout.GetRemaining();
        auto rows = MakeMenuRows(widgets.Scale, view);
        UiWidgetId first = kInvalidUiWidgetId;
        UiWidgetId preferred = kInvalidUiWidgetId;
        UiWidgetId last = modeId;
        size_t previous = 0;
        m_Buttons.resize(m_Slots.size());
        for (size_t i = 0; i < m_Slots.size(); ++i)
        {
            const auto& slot = m_Slots[i];
            auto& button = m_Buttons[i];
            button = {.Id = SlotId(slot.Slot), .RectPx = rows.Next(kMenuRowHeightDp),
                      .bEnabled = bSave ? bCanSave : bCanLoad && slot.State == ESaveSlotState::Used};
            if (!button.bEnabled)
            {
                continue;
            }
            if (first == kInvalidUiWidgetId)
            {
                first = button.Id;
            }
            else
            {
                m_Buttons[previous].NavDown = button.Id;
            }
            button.NavUp = last;
            button.NavDown = frame.BackId;
            previous = i;
            last = button.Id;
            if (slot.Slot == m_SelectedSlot)
            {
                preferred = button.Id;
            }
        }
        const UiWidgetId ids[]{first, preferred, modeId, frame.BackId};
        SetMenuInitialFocus(context, ids, preferred, m_bNeedsInitialFocus);

        const auto down = first != kInvalidUiWidgetId ? first : frame.BackId;
        auto active = GetDefaultUiControlStyle();
        active.TextColorLinear = active.AccentColorLinear;
        auto nextMode = m_Mode;
        UiRect loadBox = modes;
        if (m_Config.bManualSaveAllowed)
        {
            const float split = UiScaleModel::SnapPx(modes.X + (modes.Width - frame.SpacingPx) * 0.5f);
            const UiControlDesc save{
                .Id = kSaveId, .RectPx = UiRect::FromEdges(modes.X, modes.Y, split, modes.Bottom()),
                .bEnabled = bCanSave, .NavDown = down, .NavRight = loadId,
                .Style = bSave ? &active : nullptr,
            };
            if (DrawButton(widgets, interaction, save, strings.Get("save.title"_id)))
            {
                nextMode = EMode::Save;
            }
            loadBox = UiRect::FromEdges(split + frame.SpacingPx, modes.Y, modes.Right(), modes.Bottom());
        }
        const UiControlDesc load{
            .Id = kLoadId, .RectPx = loadBox, .bEnabled = bCanLoad, .NavDown = down,
            .NavLeft = saveId, .Style = bSave ? nullptr : &active,
        };
        if (DrawButton(widgets, interaction, load, strings.Get("save.load_title"_id)))
        {
            nextMode = EMode::Load;
        }

        const SaveSlotSummary* selected = nullptr;
        if (!m_bHasDirectory)
        {
            DrawMessage(widgets, view, "save.no_directory"_id);
        }
        else if (m_bNeedsRefresh && m_Slots.empty())
        {
            DrawMessage(widgets, view, "common.loading"_id);
        }
        else
        {
            const UiScrollListDesc list{
                .Id = kScrollId, .ViewRectPx = view,
                .ContentHeightPx = UiScaleModel::SnapPx(rows.GetUsedMainPx()),
                .WheelStepPx = frame.RowHeightPx + frame.SpacingPx,
            };
            selected = DrawSlots(context, list);
        }

        const auto footer = frame.FooterPx;
        const float backLeft = UiScaleModel::SnapPx(footer.Right() - footer.Width / 3);
        frame.FooterPx = UiRect::FromEdges(backLeft, footer.Y, footer.Right(), footer.Bottom());
        const auto status = UiRect::FromEdges(footer.X, footer.Y, backLeft - frame.SpacingPx, footer.Bottom());
        // 同じフレームに複数の決定が届いても、戻る、切り替え、スロットの順に一つだけ扱う。
        if (DrawMenuBack(context, frame, last) && m_Choice == EChoice::None)
        {
            m_Choice = EChoice::Back;
        }
        else if (nextMode != m_Mode)
        {
            SetMode(nextMode);
        }
        else if (selected)
        {
            m_SelectedSlot = selected->Slot;
            if (bSave && selected->State == ESaveSlotState::Empty)
            {
                ApplySelection();
            }
            else
            {
                m_bConfirming = true;
                m_bNeedsInitialFocus = true;
            }
        }
        DrawMessage(widgets, status, bBusy ? "save.saving"_id : m_Status);
    }

    void SaveLoadScreen::OnTick(const UiScreenTickContext& context)
    {
        UpdateSlots();
        const bool bSave = m_Mode == EMode::Save;
        const auto frame = DrawMenuFrame(context, kScreen, bSave ? "save.title"_id : "save.load_title"_id, false);
        auto& drawList = context.Widgets.DrawList;
        const auto previousLayer = drawList.GetLayer();
        if (m_bConfirming)
        {
            const auto body = bSave ? "save.overwrite.body"_id : "save.load.body"_id;
            const int answer = DrawMenuConfirm(context, kScreen, body, m_bNeedsInitialFocus);
            if (answer >= 0)
            {
                m_bConfirming = false;
                m_bNeedsInitialFocus = true;
                if (answer == 1)
                {
                    ApplySelection();
                    // 持ち主が Loaded を受け取って画面を閉じる前に、結果を描く。
                    drawList.SetLayer(UiLayer::Popup);
                    DrawMessage(context.Widgets, frame.FooterPx, m_Status);
                }
            }
        }
        else
        {
            drawList.SetLayer(UiLayer::Screen);
            DrawList(context, frame);
        }
        drawList.SetLayer(previousLayer);
    }

    bool SaveLoadScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Cancel)
        {
            return false;
        }
        if (m_bConfirming)
        {
            m_bConfirming = false;
            m_bNeedsInitialFocus = true;
        }
        else if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::Back;
        }
        return true;
    }
} // namespace Game::UI
