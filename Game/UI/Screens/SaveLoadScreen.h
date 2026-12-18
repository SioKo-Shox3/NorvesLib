// セーブとロードの画面の設定と、呼び出し側が受け取る選択結果を定義する。
#pragma once

#include "SaveLoadController.h"
#include "Text/IdentityPool.h"
#include "UI/UiControls.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    struct MenuFrame;

    struct SaveLoadScreenConfig
    {
        uint32_t FirstSlot = 0;
        uint32_t SlotCount = 3; ///< 一度に表示する件数はメニューの部品 ID に収まる範囲に制限する。
        // 寝床でのセーブを採用してもメニューからの手動セーブを残すため、既定では有効にする。
        bool bManualSaveAllowed = true;
    };

    class SaveLoadScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EMode : uint8_t { Save, Load };
        enum class EChoice : uint8_t { None, Back, Loaded };

        SaveLoadScreen();
        void SetConfig(const SaveLoadScreenConfig& config);
        /// サービスとセッションは画面を開いている間だけ借り、保存先のパスはコピーする。
        void SetServices(NorvesLib::Core::Save::SaveService* service, Game::Session::GameSession* session,
                         const NorvesLib::Core::Container::String& saveDirectory);
        void SetMode(EMode mode);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnLeave() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "SaveLoadScreen"; }

    private:
        void AttachServices();
        void ResetList();
        void UpdateSlots();
        void ApplySelection();
        const SaveSlotSummary* DrawSlots(const NorvesLib::Core::UI::UiScreenTickContext& context,
                                         const NorvesLib::Core::UI::UiScrollListDesc& list);
        void DrawList(const NorvesLib::Core::UI::UiScreenTickContext& context, MenuFrame frame);

        NorvesLib::Core::Save::SaveService* m_Service = nullptr;
        Game::Session::GameSession* m_Session = nullptr;
        NorvesLib::Core::Container::String m_SaveDirectory;
        SaveLoadController m_Controller;
        SaveLoadScreenConfig m_Config;
        NorvesLib::Core::Container::VariableArray<SaveSlotSummary> m_Slots;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::UI::UiControlDesc> m_Buttons;
        NorvesLib::Core::UI::UiScrollListState m_Scroll;
        NorvesLib::Core::Identity m_Status;
        EMode m_Mode = EMode::Save;
        EChoice m_Choice = EChoice::None;
        uint32_t m_SelectedSlot = 0;
        bool m_bEntered = false;
        bool m_bHasDirectory = false;
        bool m_bNeedsRefresh = true;
        bool m_bNeedsInitialFocus = true;
        bool m_bConfirming = false;
    };
} // namespace Game::UI
