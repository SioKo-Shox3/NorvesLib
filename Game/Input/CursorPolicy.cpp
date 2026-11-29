// 窓に適用するカーソルのモードを、渡された状態だけで判定する。
#include "CursorPolicy.h"

namespace Game::Input
{
    NorvesLib::ECursorMode EvaluateCursorMode(const CursorPolicyInput &input)
    {
        using NorvesLib::ECursorMode;
        if (!input.bWindowActive || input.bInputSuppressed)
        {
            return ECursorMode::Normal;
        }
        const bool bGamepad = input.LastDevice == NorvesLib::Core::Input::EInputDeviceKind::Gamepad;
        if (input.bMenuContext)
        {
            return bGamepad ? ECursorMode::Hidden : ECursorMode::Normal;
        }
        if (bGamepad)
        {
            return input.ContextMode == ECursorMode::Locked ? ECursorMode::Locked : ECursorMode::Hidden;
        }
        return input.ContextMode;
    }
}
