// 移動中はワールドの更新を止めずに入力を遮る。
#include "TravelCoverScreen.h"

namespace Game::UI
{
    TravelCoverScreen::TravelCoverScreen()
    {
        bBlocksInput = true;
        bShowsCursor = false;
        // 暗転中に物理更新で移動先の位置を反映するため、この画面ではポーズを要求しない。
        bPausesSimulation = false;
    }

    bool TravelCoverScreen::OnAction(NorvesLib::Core::UI::UiAction)
    {
        return true;
    }
} // namespace Game::UI
