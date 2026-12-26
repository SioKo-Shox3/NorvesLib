// 地図の行き先と寝床での選択を、移動と休息のコントローラに渡す。
#include "FastTravelMenuFlow.h"

#include "FastTravelController.h"
#include "FastTravelRegistry.h"
#include "UI/Map/MapAccess.h"
#include "UI/Map/MapRuntime.h"
#include "UI/UiScreenStack.h"

namespace Game::FastTravel
{
    namespace
    {
        constexpr const char* kNotDestination = "map.travel.not_destination";
        constexpr const char* kTravelUnavailable = "travel.unavailable";

        bool HasOtherDestination(const FastTravelRegistry& registry, const Container::String& currentId)
        {
            Container::VariableArray<Container::String> reached;
            registry.GetReachedNodeIds(reached);
            for (const auto& id : reached)
            {
                if (id != currentId)
                {
                    return true;
                }
            }
            return false;
        }
    }

    const FastTravelNode* FastTravelMenuFlow::DestinationFilter::FindSelectable(
        const Container::String& markerId, Container::String& outReasonKey) const
    {
        const auto* node = FindFastTravelNodeByMarkerId(*m_Sources.Registry, markerId);
        if (!node)
        {
            outReasonKey = kNotDestination;
            return nullptr;
        }
        const auto permission = m_Sources.Travel->CanFastTravelTo(node->Id);
        outReasonKey = permission.ReasonKey;
        return permission.bAllowed ? node : nullptr;
    }

    bool FastTravelMenuFlow::DestinationFilter::CanSelect(const UI::Map::MapMarkerView& marker,
                                                         Container::String& outReasonKey) const
    {
        return FindSelectable(marker.Id, outReasonKey) != nullptr;
    }

    FastTravelMenuFlow::~FastTravelMenuFlow()
    {
        Detach();
    }

    bool FastTravelMenuFlow::Attach(const FastTravelMenuSources& sources)
    {
        if (!sources.Screens || !sources.Map || !sources.Registry || !sources.Travel ||
            !sources.RestRegistry || !sources.Rest)
        {
            return false;
        }
        Detach();
        m_Sources = sources;
        return true;
    }

    void FastTravelMenuFlow::Detach()
    {
        Reset();
        m_Sources = {};
    }

    void FastTravelMenuFlow::Reset()
    {
        if (!m_Sources.Screens)
        {
            return;
        }

        auto& screens = *m_Sources.Screens;
        screens.RemoveNow(m_Confirm);
        screens.RemoveNow(m_Rest);
        screens.RemoveNow(m_Cover);
        auto& map = m_Sources.Map->GetScreen();
        map.EndDestinationSelect();
        screens.RemoveNow(map);
        m_Sources.Travel->Cancel();
        m_Sources.Rest->Cancel();

        m_Screen = nullptr;
        m_bMapWasOpen = false;
        m_bRestPushPending = false;
        m_RestNodeId.clear();
        m_RestOptions = {};
    }

    bool FastTravelMenuFlow::IsTravelling() const
    {
        return m_Sources.Travel->IsTravelling() || m_Sources.Rest->IsTravelling();
    }

    void FastTravelMenuFlow::SetScreen(NorvesLib::Core::UI::UiScreen* next)
    {
        if (m_Screen == next)
        {
            return;
        }

        // 旅行を始めるときは、小窓を外す前に入力を受け止める画面を積む。
        if (next)
        {
            m_Sources.Screens->RequestPush(*next);
        }
        if (m_Screen)
        {
            m_Sources.Screens->RequestRemove(*m_Screen);
        }
        m_Screen = next;
    }

    bool FastTravelMenuFlow::GetFocusedDestination(NorvesLib::Math::Vector3& outPosition) const
    {
        if (!m_Sources.Map || !m_Sources.Map->IsMapOpen())
        {
            return false;
        }
        const auto& map = m_Sources.Map->GetScreen();
        if (!map.IsDestinationSelectMode() || !m_Sources.Screens->Contains(map))
        {
            return false;
        }

        Container::String reason;
        const auto* node = m_Filter.FindSelectable(map.GetFocusedMarkerId(), reason);
        if (!node)
        {
            return false;
        }
        outPosition = node->Position;
        return true;
    }

    void FastTravelMenuFlow::Tick()
    {
        if (!m_Sources.Screens)
        {
            return;
        }

        // 確認と旅行中の画面は前回の Tick で要求したので、既に UI の更新を経ている。
        // 寝床だけは今回の Tick の直前にも要求される。
        if (m_Screen == &m_Cover)
        {
            if (!m_Sources.Screens->Contains(m_Cover))
            {
                m_Screen = nullptr;
            }
            SetScreen(IsTravelling() ? &m_Cover : nullptr);
        }
        else if (m_Screen == &m_Rest)
        {
            if (m_Sources.Screens->Contains(m_Rest))
            {
                TickRest();
            }
            else if (!m_bRestPushPending)
            {
                m_Screen = nullptr;
            }
        }
        m_bRestPushPending = false;

        // 寝床から開いた地図も、このフレームで選択を始める。
        TickMap();
    }

    void FastTravelMenuFlow::TickMap()
    {
        auto& map = m_Sources.Map->GetScreen();
        auto& travel = *m_Sources.Travel;
        const bool open = m_Sources.Map->IsMapOpen();
        // IsMapOpen は表示待ちも含む。前の地図を外した直後に開き直す場合も区別する。
        const bool stacked = open && m_Sources.Screens->Contains(map);
        if (m_bMapWasOpen && !stacked)
        {
            if (m_Screen == &m_Confirm)
            {
                SetScreen(nullptr);
            }
            if (!travel.IsTravelling())
            {
                travel.Cancel();
            }
            map.EndDestinationSelect();
            m_bMapWasOpen = false;
        }
        if (!m_bMapWasOpen && open && !m_Sources.Registry->GetNodes().empty() && !IsTravelling() &&
            travel.OpenSelection())
        {
            map.BeginDestinationSelect(m_Filter);
        }
        m_bMapWasOpen = open;
        if (!stacked)
        {
            return;
        }

        if (m_Screen == &m_Confirm)
        {
            if (m_Sources.Screens->Contains(m_Confirm))
            {
                TickConfirm();
            }
            else
            {
                m_Screen = nullptr;
                ResumeSelection();
            }
            return;
        }

        if (m_Screen || !map.IsDestinationSelectMode())
        {
            return;
        }
        Container::String markerId;
        if (!map.ConsumeSelectedDestination(markerId))
        {
            return;
        }

        const auto* node = FindFastTravelNodeByMarkerId(*m_Sources.Registry, markerId);
        if (!node)
        {
            map.SetBlockedReason(kNotDestination);
            return;
        }
        const auto permission = travel.SelectDestination(node->Id);
        if (!permission.bAllowed)
        {
            map.SetBlockedReason(permission.ReasonKey);
            return;
        }
        m_Confirm.SetDestinationNameKey(node->NameKey);
        SetScreen(&m_Confirm);
    }

    void FastTravelMenuFlow::ResumeSelection()
    {
        auto& map = m_Sources.Map->GetScreen();
        m_Sources.Travel->Cancel();
        if (m_Sources.Travel->OpenSelection() && !map.IsDestinationSelectMode())
        {
            map.BeginDestinationSelect(m_Filter);
        }
    }

    void FastTravelMenuFlow::TickConfirm()
    {
        using Choice = UI::TravelConfirmScreen::EChoice;
        const auto choice = m_Confirm.ConsumeChoice();
        if (choice == Choice::None)
        {
            return;
        }
        if (choice == Choice::Cancel)
        {
            SetScreen(nullptr);
            ResumeSelection();
            return;
        }

        const auto permission = m_Sources.Travel->Confirm();
        if (permission.bAllowed)
        {
            SetScreen(&m_Cover);
            m_Sources.Map->CloseMap();
        }
        else
        {
            SetScreen(nullptr);
            m_Sources.Map->GetScreen().SetBlockedReason(permission.ReasonKey);
        }
    }

    void FastTravelMenuFlow::RequestRest(const FastTravelRestPoint& point)
    {
        if (!m_Sources.Screens || m_Screen || m_Sources.Screens->IsModalOpen() ||
            m_Sources.Map->IsMapOpen() || IsTravelling())
        {
            return;
        }

        // 点の一覧は集め直されるので、選択に必要な内容だけを保存する。
        m_RestNodeId = point.Node.Id;
        m_RestOptions = {};
        m_RestOptions.NameKey = point.Node.NameKey;
        if (point.bCanRest)
        {
            const auto rest = m_Sources.Rest->CanFastTravelTo(m_RestNodeId);
            m_RestOptions.bCanRest = rest.bAllowed;
            m_RestOptions.BlockedReasonKey = rest.ReasonKey;
        }

        auto travel = point.bFastTravel ? m_Sources.Travel->CanFastTravel()
                                        : FastTravelPermission{false, kTravelUnavailable};
        if (travel.bAllowed && !HasOtherDestination(*m_Sources.Registry, m_RestNodeId))
        {
            travel = {false, kTravelUnavailable};
        }
        m_RestOptions.bCanTravel = travel.bAllowed;
        if (m_RestOptions.BlockedReasonKey.empty())
        {
            m_RestOptions.BlockedReasonKey = travel.ReasonKey;
        }
        m_Rest.SetOptions(m_RestOptions);
        SetScreen(&m_Rest);
        m_bRestPushPending = true;
    }

    void FastTravelMenuFlow::TickRest()
    {
        using Choice = UI::RestPointScreen::EChoice;
        switch (m_Rest.ConsumeChoice())
        {
        case Choice::None:
            return;
        case Choice::Cancel:
            SetScreen(nullptr);
            return;
        case Choice::Travel:
            if (m_Sources.Map->OpenMap())
            {
                SetScreen(nullptr);
            }
            else
            {
                const auto check = UI::Map::CanOpenMap(m_Sources.Map->GetOpenContext());
                if (!check.ReasonKey.empty())
                {
                    m_RestOptions.BlockedReasonKey = check.ReasonKey;
                    m_Rest.SetOptions(m_RestOptions);
                }
            }
            return;
        case Choice::Rest:
            break;
        }

        auto& rest = *m_Sources.Rest;
        auto permission = rest.OpenSelection() ? rest.SelectDestination(m_RestNodeId)
                                               : FastTravelPermission{false, FastTravelReasonKeys::Busy};
        if (permission.bAllowed)
        {
            permission = rest.Confirm();
        }
        if (permission.bAllowed)
        {
            SetScreen(&m_Cover);
            return;
        }

        rest.Cancel();
        m_RestOptions.BlockedReasonKey = permission.ReasonKey;
        m_Rest.SetOptions(m_RestOptions);
    }
} // namespace Game::FastTravel
