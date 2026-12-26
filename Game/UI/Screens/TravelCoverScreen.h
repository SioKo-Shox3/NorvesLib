// 移動中の入力を受け止める、何も描かない画面を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class TravelCoverScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        TravelCoverScreen();
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "TravelCoverScreen"; }
    };
} // namespace Game::UI
