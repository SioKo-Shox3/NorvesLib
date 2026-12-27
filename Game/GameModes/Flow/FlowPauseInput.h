// プレイ中にポーズメニューを開く入力を受け付ける。
#pragma once

#include "Core/Public/Input/IInputController.h"

#include <cstdint>

namespace Game::GameModes
{
    /// Esc かゲームパッドの Start が押されたことを次の Tick まで覚える。GameThread 専用。
    class FlowPauseInput final : public NorvesLib::Core::Input::IInputController
    {
    public:
        /// 要求があれば消して true を返す。
        bool ConsumeRequest();
        /// 登録する前に、要求と Start の押下状態を消す。
        void Reset();

        bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
        bool OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event) override;
        void OnInputReset() override;
        const char* DebugName() const override
        {
            return "FlowPauseInput";
        }

    private:
        bool OnGamepadSample(const NorvesLib::Core::Input::GamepadSampleEvent& event) override;

        bool m_bRequested = false;
        uint8_t m_StartLatchedMask = 0; ///< Start を押してから離すまで、スロットごとに 1 ビットを立てる。
    };
} // namespace Game::GameModes
