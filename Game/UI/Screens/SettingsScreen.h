// 設定画面の操作と、外部から差し替えられるアクセシビリティの行を定義する。
#pragma once

#include "DisplaySettingsModel.h"
#include "HdrCalibrationPanel.h"
#include "RebindController.h"
#include "SettingsModel.h"
#include "Delegate/Delegate.h"
#include "UI/UiControls.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    struct SettingsExtraRow
    {
        NorvesLib::Core::Identity LabelKey;
        NorvesLib::Core::UI::UiSliderRange Range;
        NorvesLib::Core::Delegate<float> Get;
        NorvesLib::Core::Delegate<void, float> Set;
    };

    class SettingsScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t { None, Back };

        SettingsScreen();
        /// 画面を開く前に指定し、閉じるまで設定を借りる。未指定でも表示倍率は変更できる。
        void SetInputSettings(Game::Input::GameInputSettings* settings);
        /// 行を渡すと、組み込みのアクセシビリティの行の代わりに使う。
        /// 行と呼び出し先は持ち主が画面より長く生かす。
        void SetAccessibilityRows(NorvesLib::Core::Container::Span<const SettingsExtraRow> rows);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnLeave() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "SettingsScreen"; }

    private:
        enum class ERow : uint8_t
        {
            Heading, Volume, Scale, Borderless, Monitor, Resolution, VSync, FrameLimit,
            HdrMode, PaperWhite, HdrCalibration, Language, Binding, Accessibility, ColorVisionMode, OutlineMode, OutlineOccluded,
            PromptTheme, Extra
        };
        struct Row
        {
            ERow Kind;
            NorvesLib::Core::Identity LabelKey;
            size_t Index;
            NorvesLib::Core::UI::UiControlDesc Control;
        };

        bool SaveSettings();
        void Back();
        void EndCalibration(bool bCommit);
        void BuildRows(bool bEnabled);
        void DrawRow(const NorvesLib::Core::UI::UiScreenTickContext& context, const Row& row,
                     const NorvesLib::Core::UI::UiRect& box, float& uiScale, bool& bUiScaleChanged);

        Game::Input::GameInputSettings* m_InputSettings = nullptr;
        NorvesLib::Core::Container::Span<const SettingsExtraRow> m_ExtraRows;
        SettingsModel m_Model;
        DisplaySettingsModel m_Display;
        HdrCalibrationPanel m_Calibration;
        RebindController m_Rebind;
        NorvesLib::Core::Container::VariableArray<Row> m_Rows;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::UI::UiWidgetId> m_EnabledIds;
        NorvesLib::Core::UI::UiScrollListState m_Scroll;
        NorvesLib::Core::UI::UiWidgetId m_FocusRowId = NorvesLib::Core::UI::kInvalidUiWidgetId;
        NorvesLib::Core::Identity m_Error;
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
        bool m_bCancelCapture = false;
        bool m_bCancelCalibration = false;
    };
} // namespace Game::UI
