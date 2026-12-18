// 全画面の地図と、呼び出し側に返す操作を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI::Map
{
    /// 地図の板・霧・マーカーはこの画面に後から追加する。
    class MapScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Back = 1
        };

        MapScreen();
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "MapScreen"; }

    private:
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI::Map
