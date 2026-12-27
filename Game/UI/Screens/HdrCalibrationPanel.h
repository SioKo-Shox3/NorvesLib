// 設定画面を開いたまま、白と画面の最大の明るさを調整する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class DisplaySettingsModel;

    class HdrCalibrationPanel
    {
    public:
        enum class Result : uint8_t { None, Commit, Cancel };

        void Begin(DisplaySettingsModel& display);
        Result Draw(const NorvesLib::Core::UI::UiScreenTickContext& context, DisplaySettingsModel& display);
        void End(DisplaySettingsModel& display, bool bCommit);

    private:
        bool m_bNeedsInitialFocus = true;
        bool m_bRestorePrompt = false;
    };
} // namespace Game::UI
