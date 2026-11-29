// 窓に適用するカーソルのモードを、渡された状態だけで判定する。
#include "CursorPolicy.h"

namespace Game::Input
{
    NorvesLib::ECursorMode EvaluateCursorMode(const CursorPolicyInput &input)
    {
        using NorvesLib::ECursorMode;
        if (!input.bWindowActive)
        {
            return ECursorMode::Normal;
        }
        if (input.LastDevice == NorvesLib::Core::Input::EInputDeviceKind::Gamepad)
        {
            return input.ContextMode == ECursorMode::Locked ? ECursorMode::Locked : ECursorMode::Hidden;
        }
        return input.bMenuContext ? ECursorMode::Normal : input.ContextMode;
    }
}
