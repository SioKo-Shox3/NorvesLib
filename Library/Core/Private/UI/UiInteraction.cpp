// 毎フレーム登録する UI 部品のフォーカス、ホバー、押下、決定を扱う。
#include "UI/UiInteraction.h"

#include "Logging/LogMacros.h"
#include <algorithm>
#include <limits>

namespace NorvesLib::Core::UI
{
    UiWidgetState UiInteraction::Register(const UiFocusable& item)
    {
        UiWidgetState state;
        state.bEnabled = item.bEnabled;
        if (item.Id == kInvalidUiWidgetId)
        {
            return state;
        }

        if (std::ranges::find(m_Current, item.Id, &UiFocusable::Id) == m_Current.end())
        {
            UiFocusable entry = item;
            entry.Scope = m_Scope;
            if (entry.HitClipPx.IsEmpty() && !m_HitClips.empty())
            {
                entry.HitClipPx = m_HitClips.back();
                if (entry.HitClipPx.IsEmpty())
                {
                    // 空の HitClipPx は「制限なし」を表す。交わりが空なら部品の右外を指定する。
                    entry.HitClipPx = {entry.RectPx.Right(), entry.RectPx.Y, 1.0f, 1.0f};
                }
            }
            m_Current.push_back(entry);
        }
#ifdef _DEBUG
        else if (!m_bWarnedDuplicate)
        {
            NORVES_LOG_WARNING("UiInteraction", "同一フレームに同じ部品 ID が複数回登録されました。id=%u", item.Id);
            m_bWarnedDuplicate = true;
        }
#endif

        if (!item.bEnabled || m_Scope < m_InputScopeFloor)
        {
            return state;
        }

        state.bHovered = item.Id == m_Hovered;
        state.bFocused = item.Id == m_Focus;
        state.bPressed = m_bPointerDown && item.Id == m_PressedId;
        state.bActivated = std::ranges::find(m_Activated, item.Id) != m_Activated.end();
        const auto steps = std::ranges::find(m_ValueSteps, item.Id, &ValueStepEntry::Id);
        if (steps != m_ValueSteps.end())
        {
            state.ValueSteps = steps->Steps;
        }
        return state;
    }

    void UiInteraction::SetScope(uint32_t scope)
    {
        m_Scope = scope;
    }

    uint32_t UiInteraction::GetScope() const
    {
        return m_Scope;
    }

    void UiInteraction::PushHitClip(const UiRect& rectPx)
    {
        m_HitClips.push_back(m_HitClips.empty() ? rectPx : UiRect::Intersect(m_HitClips.back(), rectPx));
    }

    void UiInteraction::PopHitClip()
    {
        if (!m_HitClips.empty())
        {
            m_HitClips.pop_back();
        }
    }

    float UiInteraction::GetPointerX() const
    {
        return m_PointerX;
    }

    float UiInteraction::GetPointerY() const
    {
        return m_PointerY;
    }

    bool UiInteraction::IsPointerDown() const
    {
        return m_bPointerDown;
    }

    UiWidgetId UiInteraction::GetPressedId() const
    {
        return m_PressedId;
    }

    float UiInteraction::ConsumeScroll(const UiRect& regionPx)
    {
        if (m_Scroll == 0.0f || !regionPx.Contains(m_PointerX, m_PointerY))
        {
            return 0.0f;
        }
        const float delta = m_Scroll;
        m_Scroll = 0.0f;
        return delta;
    }

    size_t UiInteraction::GetCurrentCount() const
    {
        return m_Current.size();
    }

    Container::Span<const UiFocusable> UiInteraction::GetCurrentFocusables() const
    {
        return m_Current;
    }

    void UiInteraction::BeginInputFrame()
    {
        m_Activated.clear();
        m_ValueSteps.clear();
        m_Scroll = 0.0f;
    }

    void UiInteraction::SetPointerPosition(float x, float y)
    {
        m_PointerX = x;
        m_PointerY = y;
    }

    void UiInteraction::SetPointerDown(bool bDown, UiWidgetId pressedId)
    {
        m_bPointerDown = bDown;
        m_PressedId = bDown ? pressedId : kInvalidUiWidgetId;
    }

    void UiInteraction::SetHovered(UiWidgetId id)
    {
        m_Hovered = id;
    }

    UiWidgetId UiInteraction::GetHovered() const
    {
        return m_Hovered;
    }

    void UiInteraction::SetFocus(UiWidgetId id, bool bFromPointer)
    {
        m_Focus = id;
        m_bFocusFromPointer = bFromPointer;
    }

    UiWidgetId UiInteraction::GetFocus() const
    {
        return m_Focus;
    }

    bool UiInteraction::IsFocusFromPointer() const
    {
        return m_bFocusFromPointer;
    }

    void UiInteraction::Activate(UiWidgetId id)
    {
        if (id != kInvalidUiWidgetId && std::ranges::find(m_Activated, id) == m_Activated.end())
        {
            m_Activated.push_back(id);
        }
    }

    void UiInteraction::AddValueSteps(UiWidgetId id, int32_t steps)
    {
        if (id == kInvalidUiWidgetId || steps == 0)
        {
            return;
        }
        const auto entry = std::ranges::find(m_ValueSteps, id, &ValueStepEntry::Id);
        if (entry == m_ValueSteps.end())
        {
            m_ValueSteps.push_back({id, steps});
            return;
        }

        const int64_t sum = static_cast<int64_t>(entry->Steps) + steps;
        entry->Steps = static_cast<int32_t>(std::clamp<int64_t>(sum, std::numeric_limits<int32_t>::min(),
                                                                std::numeric_limits<int32_t>::max()));
    }

    void UiInteraction::AddScroll(float delta)
    {
        m_Scroll += delta;
    }

    void UiInteraction::SetInputScopeFloor(uint32_t floor)
    {
        m_InputScopeFloor = floor;
    }

    uint32_t UiInteraction::GetInputScopeFloor() const
    {
        return m_InputScopeFloor;
    }

    Container::Span<const UiFocusable> UiInteraction::GetCompletedFocusables() const
    {
        return m_Completed;
    }

    void UiInteraction::EndFrame()
    {
        m_Current.swap(m_Completed);
        m_Current.clear();
        m_HitClips.clear();
        m_Scope = 0;
    }

    void UiInteraction::Reset()
    {
        *this = UiInteraction{};
    }
} // namespace NorvesLib::Core::UI
