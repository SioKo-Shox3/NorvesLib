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
        if (!m_bScopeAcceptsInput || item.Id == kInvalidUiWidgetId)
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
        state.bPointerOperated = item.Id == m_PointerOpId;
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

    void UiInteraction::SetScopeAcceptsInput(bool bAccepts)
    {
        m_bScopeAcceptsInput = bAccepts;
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

    float UiInteraction::GetPointerOperationX() const
    {
        return m_PointerOpX;
    }

    float UiInteraction::GetPointerOperationY() const
    {
        return m_PointerOpY;
    }

    bool UiInteraction::IsPointerDown() const
    {
        return m_bPointerDown;
    }

    UiWidgetId UiInteraction::GetPressedId() const
    {
        return m_PressedId;
    }

    void UiInteraction::RegisterScrollTarget(UiWidgetId id, const UiRect& viewPx)
    {
        if (!m_bScopeAcceptsInput || id == kInvalidUiWidgetId)
        {
            return;
        }
        const UiRect view = m_HitClips.empty() ? viewPx : UiRect::Intersect(m_HitClips.back(), viewPx);
        m_CurrentScrollTargets.push_back({id, view, m_Scope});
    }

    float UiInteraction::ConsumeScroll(UiWidgetId id)
    {
        if (!m_bScopeAcceptsInput || m_Scope != m_ScrollTargetScope || id != m_ScrollTargetId)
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
        if (!m_bPointerDown)
        {
            m_PointerOpId = kInvalidUiWidgetId;
            m_PointerOpX = 0.0f;
            m_PointerOpY = 0.0f;
        }
        m_ScrollTargetId = kInvalidUiWidgetId;
        m_ScrollTargetScope = 0;
        m_Scroll = 0.0f;
    }

    void UiInteraction::SetPointerPosition(float x, float y)
    {
        m_PointerX = x;
        m_PointerY = y;
        if (m_bPointerDown)
        {
            m_PointerOpX = x;
            m_PointerOpY = y;
        }
    }

    void UiInteraction::SetPointerDown(bool bDown, UiWidgetId pressedId)
    {
        m_bPointerDown = bDown;
        m_PressedId = bDown ? pressedId : kInvalidUiWidgetId;
        // 同じ入力フレームで離しても、部品の更新までは最後の操作位置を残す。
        if (bDown)
        {
            m_PointerOpId = pressedId;
            m_PointerOpX = m_PointerX;
            m_PointerOpY = m_PointerY;
        }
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
        if (!bFromPointer)
        {
            m_bFocusFollowPaused = false;
        }
    }

    UiWidgetId UiInteraction::GetFocus() const
    {
        return m_Focus;
    }

    bool UiInteraction::IsFocusFromPointer() const
    {
        return m_bFocusFromPointer;
    }

    bool UiInteraction::IsFocusFollowEnabled() const
    {
        return !m_bFocusFromPointer && !m_bFocusFollowPaused;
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

    bool UiInteraction::AddScroll(float delta, float x, float y)
    {
        for (auto it = m_CompletedScrollTargets.rbegin(); it != m_CompletedScrollTargets.rend(); ++it)
        {
            if (it->Scope < m_InputScopeFloor || !it->ViewRectPx.Contains(x, y))
            {
                continue;
            }
            if (it->Id != m_ScrollTargetId || it->Scope != m_ScrollTargetScope)
            {
                m_ScrollTargetId = it->Id;
                m_ScrollTargetScope = it->Scope;
                m_Scroll = 0.0f;
            }
            m_Scroll += delta;
            m_bFocusFollowPaused = true;
            return true;
        }
        return false;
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

    Container::Span<const UiScrollTarget> UiInteraction::GetCompletedScrollTargets() const
    {
        return m_CompletedScrollTargets;
    }

    void UiInteraction::EndFrame()
    {
        m_Current.swap(m_Completed);
        m_Current.clear();
        m_CurrentScrollTargets.swap(m_CompletedScrollTargets);
        m_CurrentScrollTargets.clear();
        m_HitClips.clear();
        m_Scope = 0;
        m_bScopeAcceptsInput = true;
    }

    void UiInteraction::Reset()
    {
        *this = UiInteraction{};
    }
} // namespace NorvesLib::Core::UI
