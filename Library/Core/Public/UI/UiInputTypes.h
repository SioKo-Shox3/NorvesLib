// UI の部品 ID、操作、フォーカス候補と入力イベントを定義する。
#pragma once

#include "Container/StringView.h"
#include "Input/InputTypes.h"
#include "UI/UiTypes.h"

namespace NorvesLib::Core::UI
{
    using UiWidgetId = uint32_t;
    inline constexpr UiWidgetId kInvalidUiWidgetId = 0;

    /// 親の ID があれば下位バイトから順に混ぜ、続いて名前の各バイトを FNV-1a で畳み込む。
    inline UiWidgetId MakeUiWidgetId(Container::AnsiStringView name, UiWidgetId seed = kInvalidUiWidgetId)
    {
        constexpr uint32_t prime = 16777619u;
        uint32_t hash = 2166136261u;
        if (seed != kInvalidUiWidgetId)
        {
            for (uint32_t shift = 0; shift < 32; shift += 8)
            {
                hash = (hash ^ static_cast<uint8_t>(seed >> shift)) * prime;
            }
        }
        for (char byte : name)
        {
            hash = (hash ^ static_cast<uint8_t>(byte)) * prime;
        }
        return hash == kInvalidUiWidgetId ? 1u : hash;
    }

    enum class UiNavDirection : uint8_t { Up, Down, Left, Right };

    /// 決定・戻る・方向移動・Tab によるフォーカス巡回・タブ切り替え。
    enum class UiAction : uint8_t
    {
        None, Confirm, Cancel, NavUp, NavDown, NavLeft, NavRight, FocusNext, FocusPrev, TabPrev, TabNext, Count
    };

    inline bool TryGetNavDirection(UiAction action, UiNavDirection& outDirection)
    {
        switch (action)
        {
        case UiAction::NavUp:
            outDirection = UiNavDirection::Up;
            return true;
        case UiAction::NavDown:
            outDirection = UiNavDirection::Down;
            return true;
        case UiAction::NavLeft:
            outDirection = UiNavDirection::Left;
            return true;
        case UiAction::NavRight:
            outDirection = UiNavDirection::Right;
            return true;
        default:
            return false;
        }
    }

    enum class UiInputDevice : uint8_t { KeyboardMouse, Gamepad };

    /// フォーカスの候補。登録順が Tab での巡回順になる。
    struct UiFocusable
    {
        UiWidgetId Id = kInvalidUiWidgetId;
        UiRect RectPx;    ///< 方向移動に使うクリップ前の矩形。
        UiRect HitClipPx; ///< 当たり判定を制限する窓。空なら部品の矩形全体を使う。
        bool bEnabled = true;
        bool bCapturesHorizontal = false; ///< Slider などで左右の入力を値の変更に使う。

        // 方向移動の明示的なリンク。
        UiWidgetId NavUp = kInvalidUiWidgetId;
        UiWidgetId NavDown = kInvalidUiWidgetId;
        UiWidgetId NavLeft = kInvalidUiWidgetId;
        UiWidgetId NavRight = kInvalidUiWidgetId;
        uint32_t Scope = 0; ///< UiInteraction が登録時に設定する。0 は画面の外（HUD）。

        UiRect GetHitRect() const
        {
            return HitClipPx.IsEmpty() ? RectPx : UiRect::Intersect(RectPx, HitClipPx);
        }
    };

    enum class UiInputEventType : uint8_t { PointerMove, PointerDown, PointerUp, Scroll, Action };

    /// ポインタ座標は UI と共通のクライアント px。PointerDown と PointerUp は左ボタンだけを扱う。
    struct UiInputEvent
    {
        UiInputEventType Type = UiInputEventType::PointerMove;
        UiAction Action = UiAction::None;
        Input::InputAction Phase = Input::InputAction::Pressed;
        float X = 0.0f;
        float Y = 0.0f;
        float ScrollDelta = 0.0f;
        UiInputDevice Device = UiInputDevice::KeyboardMouse;
    };
} // namespace NorvesLib::Core::UI
