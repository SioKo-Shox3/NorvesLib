// 画面を積む要求を Tick で反映し、ポーズ、入力文脈、カーソル要求の変化を通知する。
#include "UI/UiScreenStack.h"
#include "Engine/SimulationPauseState.h"
#include "Logging/LogMacros.h"
#include "UI/IUiHost.h"
#include "UI/UiScreen.h"
#include <algorithm>
#include <cassert>

namespace NorvesLib::Core::UI
{
    UiScreenStack::~UiScreenStack()
    {
        SetPausePushed(false);
    }

    void UiScreenStack::SetHost(IUiHost* host)
    {
        if (m_Host == host)
        {
            return;
        }

        const auto notifyActive = [this](bool bActive)
        {
            if (m_Host)
            {
                if (m_bPauseNotified)
                {
                    m_Host->OnSimulationPauseChanged(bActive);
                }
                if (m_bModalNotified)
                {
                    m_Host->OnInputContextChanged(bActive);
                }
                if (m_bCursorNotified)
                {
                    m_Host->OnCursorRequestChanged(bActive);
                }
            }
        };
        notifyActive(false);
        m_Host = host;
        notifyActive(true);
    }

    IUiHost* UiScreenStack::GetHost() const
    {
        return m_Host;
    }

    void UiScreenStack::BindPauseState(Engine::SimulationPauseState* pauseState)
    {
        if (m_PauseState == pauseState)
        {
            return;
        }
        SetPausePushed(false);
        m_PauseState = pauseState;
        SetPausePushed(m_bPauseNotified);
    }

    void UiScreenStack::SetPausePushed(bool bRequested)
    {
        if (!m_PauseState || bRequested == m_bPausePushed)
        {
            return;
        }

        // 理由の変化は同期通知されるので、先にこの積みが持つ要求の有無を更新する。
        m_bPausePushed = bRequested;
        if (!bRequested)
        {
            m_PauseState->Pop(Engine::EPauseReason::Menu);
        }
        else if (!m_PauseState->Push(Engine::EPauseReason::Menu))
        {
            m_bPausePushed = false;
        }
    }

    void UiScreenStack::RequestPush(UiScreen& screen)
    {
        m_Pending.push_back({ERequestType::Push, &screen});
    }

    void UiScreenStack::RequestRemove(UiScreen& screen)
    {
        m_Pending.push_back({ERequestType::Remove, &screen});
    }

    void UiScreenStack::RequestPop()
    {
        m_Pending.push_back({ERequestType::Pop});
    }

    void UiScreenStack::RequestClear()
    {
        m_Pending.push_back({ERequestType::Clear});
    }

    size_t UiScreenStack::FindScreenIndex(const UiScreen& screen) const
    {
        const auto it = std::ranges::find(m_Entries, &screen, &Entry::Screen);
        return static_cast<size_t>(it - m_Entries.begin());
    }

    void UiScreenStack::LeaveAt(size_t index)
    {
        UiScreen* screen = m_Entries[index].Screen;
        m_Entries.erase(m_Entries.begin() + index);
        screen->OnLeave();
    }

    void UiScreenStack::RemoveNow(UiScreen& screen)
    {
        const auto cancelRequests = [&]()
        {
            const auto first = m_Pending.begin() + m_NextRequest;
            const auto end = std::remove_if(first, m_Pending.end(),
                [&](const Request& request) { return request.Screen == &screen; });
            m_Pending.erase(end, m_Pending.end());
        };

        cancelRequests();
        const size_t index = FindScreenIndex(screen);
        if (index < m_Entries.size())
        {
            LeaveAt(index);
            // 所有者がこの直後に破棄できるよう、OnLeave で自分を積み直す要求も取り消す。
            cancelRequests();
        }
        if (m_NextRequest == 0)
        {
            NotifyAggregates();
        }
    }

    void UiScreenStack::ApplyPending()
    {
        if (m_NextRequest != 0 || m_Pending.empty())
        {
            return;
        }

        constexpr size_t kMaxRequests = 256;
        while (m_NextRequest < m_Pending.size() && m_NextRequest < kMaxRequests)
        {
            // 画面からの要求で配列が伸びても、処理中の要求は有効なままにする。
            const Request request = m_Pending[m_NextRequest++];
            switch (request.Type)
            {
            case ERequestType::Push:
            {
                UiScreen& screen = *request.Screen;
                if (Contains(screen))
                {
#if NORVES_BUILD_DEBUG
                    LOG_WARNING("既に積まれている UI 画面への追加要求を無視しました");
#endif
                    break;
                }
                m_Entries.push_back({&screen, m_NextScope++, screen.bPausesSimulation,
                                     screen.bBlocksInput, screen.bShowsCursor});
                screen.OnEnter();
                break;
            }
            case ERequestType::Remove:
            {
                const size_t index = FindScreenIndex(*request.Screen);
                if (index < m_Entries.size())
                {
                    LeaveAt(index);
                }
                break;
            }
            case ERequestType::Pop:
                if (!m_Entries.empty())
                {
                    LeaveAt(m_Entries.size() - 1);
                }
                break;
            case ERequestType::Clear:
                while (!m_Entries.empty())
                {
                    LeaveAt(m_Entries.size() - 1);
                }
                break;
            }
        }

        m_Pending.erase(m_Pending.begin(), m_Pending.begin() + m_NextRequest);
        m_NextRequest = 0;
        if (!m_Pending.empty())
        {
            LOG_WARNING("UI 画面の要求が 256 件を超えたため、残り %zu 件は次回反映します", m_Pending.size());
        }
        NotifyAggregates();
    }

    void UiScreenStack::NotifyAggregates()
    {
        bool bPause = false;
        bool bModal = false;
        bool bCursor = false;
        for (const Entry& entry : m_Entries)
        {
            bPause |= entry.bPausesSimulation;
            bModal |= entry.bBlocksInput;
            bCursor |= entry.bShowsCursor;
        }

        if (m_bPauseNotified != bPause)
        {
            m_bPauseNotified = bPause;
            SetPausePushed(bPause);
            if (m_Host)
            {
                m_Host->OnSimulationPauseChanged(bPause);
            }
        }
        if (m_bModalNotified != bModal)
        {
            m_bModalNotified = bModal;
            if (m_Host)
            {
                m_Host->OnInputContextChanged(bModal);
            }
        }
        if (m_bCursorNotified != bCursor)
        {
            m_bCursorNotified = bCursor;
            if (m_Host)
            {
                m_Host->OnCursorRequestChanged(bCursor);
            }
        }
    }

    bool UiScreenStack::DispatchAction(UiAction action)
    {
        for (size_t i = m_Entries.size(); i > 0; --i)
        {
            if (!AcceptsInputAt(i - 1))
            {
                continue;
            }
            const Entry& entry = m_Entries[i - 1];
            if (entry.Screen->OnAction(action))
            {
                return true;
            }
            if (entry.bBlocksInput)
            {
                break;
            }
        }
        return false;
    }

    bool UiScreenStack::IsModalOpen() const
    {
        return std::ranges::any_of(m_Entries, &Entry::bBlocksInput);
    }

    bool UiScreenStack::IsPauseRequested() const
    {
        return std::ranges::any_of(m_Entries, &Entry::bPausesSimulation);
    }

    bool UiScreenStack::IsCursorRequested() const
    {
        return std::ranges::any_of(m_Entries, &Entry::bShowsCursor);
    }

    uint32_t UiScreenStack::GetInputScopeFloor() const
    {
        for (auto it = m_Entries.rbegin(); it != m_Entries.rend(); ++it)
        {
            if (it->bBlocksInput)
            {
                return it->Scope;
            }
        }
        return 0;
    }

    size_t UiScreenStack::GetCount() const
    {
        return m_Entries.size();
    }

    UiScreen& UiScreenStack::GetAt(size_t index) const
    {
        assert(index < m_Entries.size());
        return *m_Entries[index].Screen;
    }

    uint32_t UiScreenStack::GetScopeAt(size_t index) const
    {
        assert(index < m_Entries.size());
        return m_Entries[index].Scope;
    }

    bool UiScreenStack::AcceptsInputAt(size_t index) const
    {
        assert(index < m_Entries.size());
        const Entry& entry = m_Entries[index];
        return entry.bBlocksInput || entry.bShowsCursor;
    }

    UiScreen* UiScreenStack::GetTop() const
    {
        return m_Entries.empty() ? nullptr : m_Entries.back().Screen;
    }

    bool UiScreenStack::Contains(const UiScreen& screen) const
    {
        return FindScreenIndex(screen) < m_Entries.size();
    }
} // namespace NorvesLib::Core::UI
