// ポインタ、キーボード、ゲームパッドの入力を地図画面の操作にまとめる。
#include "UI/Map/MapScreenInput.h"

#include "Input/InputState.h"
#include "UI/UiInteraction.h"
#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        using NorvesLib::Core::Input::GamepadAxis;
        using NorvesLib::Core::Input::GamepadSlotCount;
        using NorvesLib::Core::Input::GamepadTrigger;
        using NorvesLib::Core::Input::InputState;
        using NorvesLib::Core::Input::KeyCode;

        void ApplyGamepad(const InputState& state, double dt, const MapScreenInputSettings& settings,
                          MapScreenCommands& commands)
        {
            // 軸ごとに最も大きく倒した値を符号付きで選び、トリガーは左右別に最大値を取る。
            float x = 0.0f;
            float y = 0.0f;
            float left = 0.0f;
            float right = 0.0f;
            for (uint8_t slot = 0; slot < GamepadSlotCount; ++slot)
            {
                const float slotX = state.GetGamepadAxis(slot, GamepadAxis::LeftX);
                const float slotY = state.GetGamepadAxis(slot, GamepadAxis::LeftY);
                if (std::abs(slotX) > std::abs(x)) x = slotX;
                if (std::abs(slotY) > std::abs(y)) y = slotY;
                left = (std::max)(left, state.GetGamepadTrigger(slot, GamepadTrigger::Left));
                right = (std::max)(right, state.GetGamepadTrigger(slot, GamepadTrigger::Right));
            }

            if (std::abs(x) < settings.StickDeadzone) x = 0.0f;
            if (std::abs(y) < settings.StickDeadzone) y = 0.0f;
            if (left < settings.TriggerDeadzone) left = 0.0f;
            if (right < settings.TriggerDeadzone) right = 0.0f;

            commands.PanXPx -= x * settings.StickPanSpeedPxPerSecond * dt;
            commands.PanYPx += y * settings.StickPanSpeedPxPerSecond * dt;
            commands.ZoomFactor *= std::pow(settings.TriggerZoomPerSecond, (right - left) * dt);
        }
    }

    void MapScreenInput::Reset(const InputState* state)
    {
        m_bPointerDown = false;
        m_bDragging = false;
        m_bQDown = state && state->IsKeyDown(KeyCode::Q);
        m_bEDown = state && state->IsKeyDown(KeyCode::E);
    }

    MapScreenCommands MapScreenInput::Update(const InputState* state, NorvesLib::Core::UI::UiInteraction& interaction,
                                            NorvesLib::Core::UI::UiWidgetId scrollTargetId,
                                            const NorvesLib::Core::UI::UiRect& mapRectPx, float realDeltaSeconds,
                                            const MapScreenInputSettings& settings)
    {
        MapScreenCommands commands;
        const float pointerX = interaction.GetPointerX();
        const float pointerY = interaction.GetPointerY();
        const bool bPointerDown = interaction.IsPointerDown();
        if (!bPointerDown)
        {
            m_bDragging = false;
        }
        else if (!m_bPointerDown)
        {
            m_bDragging = mapRectPx.Contains(pointerX, pointerY);
        }
        else if (m_bDragging)
        {
            commands.PanXPx = pointerX - m_LastPointerX;
            commands.PanYPx = pointerY - m_LastPointerY;
        }
        m_bPointerDown = bPointerDown;
        m_LastPointerX = pointerX;
        m_LastPointerY = pointerY;
        commands.bDragging = m_bDragging;

        interaction.RegisterScrollTarget(scrollTargetId, mapRectPx);
        const float wheelSteps = interaction.ConsumeScroll(scrollTargetId);
        if (wheelSteps != 0.0f)
        {
            commands.ZoomFactor *= std::pow(settings.WheelZoomStep, wheelSteps);
            commands.ZoomCenterXPx = pointerX;
            commands.ZoomCenterYPx = pointerY;
        }
        else
        {
            commands.ZoomCenterXPx = mapRectPx.X + mapRectPx.Width * 0.5;
            commands.ZoomCenterYPx = mapRectPx.Y + mapRectPx.Height * 0.5;
        }

        if (state)
        {
            const double dt = std::isfinite(realDeltaSeconds) && realDeltaSeconds > 0.0f ? realDeltaSeconds : 0.0;
            const double keyPan = settings.KeyPanSpeedPxPerSecond * dt;
            if (state->IsKeyDown(KeyCode::Right)) commands.PanXPx -= keyPan;
            if (state->IsKeyDown(KeyCode::Left)) commands.PanXPx += keyPan;
            if (state->IsKeyDown(KeyCode::Up)) commands.PanYPx += keyPan;
            if (state->IsKeyDown(KeyCode::Down)) commands.PanYPx -= keyPan;

            const bool bZoomIn = state->IsKeyDown(KeyCode::Equal) || state->IsKeyDown(KeyCode::NumpadAdd);
            const bool bZoomOut = state->IsKeyDown(KeyCode::Minus) || state->IsKeyDown(KeyCode::NumpadSubtract);
            if (bZoomIn != bZoomOut)
            {
                commands.ZoomFactor *= std::pow(settings.KeyZoomPerSecond, bZoomIn ? dt : -dt);
            }
            ApplyGamepad(*state, dt, settings, commands);

            const bool bQDown = state->IsKeyDown(KeyCode::Q);
            const bool bEDown = state->IsKeyDown(KeyCode::E);
            if (bQDown && !m_bQDown) --commands.CycleSteps;
            if (bEDown && !m_bEDown) ++commands.CycleSteps;
            m_bQDown = bQDown;
            m_bEDown = bEDown;
        }

        if (!std::isfinite(commands.ZoomFactor)) commands.ZoomFactor = 1.0;
        return commands;
    }
}
