// 最後に使った入力装置と窓・入力文脈の状態からカーソルのモードを決める。
#pragma once

#include "Core/Public/Application/CursorMode.h"
#include "Core/Public/Input/ActiveDeviceKind.h"

namespace Game::Input
{
    struct CursorPolicyInput
    {
        NorvesLib::Core::Input::EInputDeviceKind LastDevice = NorvesLib::Core::Input::EInputDeviceKind::KeyboardMouse;
        bool bWindowActive = true;
        bool bInputSuppressed = false;
        bool bMenuContext = false;
        NorvesLib::ECursorMode ContextMode = NorvesLib::ECursorMode::Normal;
    };

    /**
     * @brief 上から順に最初に一致した条件でカーソルのモードを決める。
     *
     * | 条件 | 返すモード |
     * |------|------------|
     * | 窓が非アクティブ | Normal |
     * | 入力の抑止中（リバインドの捕捉・デバッグオーバーレイ） | Normal |
     * | メニューの文脈で、最後の装置がゲームパッド | Hidden |
     * | メニューの文脈で、最後の装置がキーボード・マウス | Normal |
     * | 最後の装置がゲームパッドで、文脈の要求が Locked | Locked |
     * | 最後の装置がゲームパッド | Hidden |
     * | その他 | 文脈の要求どおり |
     */
    NorvesLib::ECursorMode EvaluateCursorMode(const CursorPolicyInput &input);
}
