// オーバーレイの開閉通知と Dialog のポーズ要求を結び付ける。
#include "Store/StoreOverlayPauseLink.h"

#include "Store/IStoreService.h"
#include "Engine/SimulationPauseState.h"

namespace NorvesLib::Modules::Store
{
    StoreOverlayPauseLink::~StoreOverlayPauseLink()
    {
        Unbind();
    }

    void StoreOverlayPauseLink::Bind(IStoreService& service, Core::Engine::SimulationPauseState& pauseState)
    {
        if (m_Service != &service || m_PauseState != &pauseState)
        {
            Unbind();
            m_Service = &service;
            m_PauseState = &pauseState;
            service.OnOverlayActiveChanged().Add(this, &StoreOverlayPauseLink::HandleOverlayActiveChanged);
        }
        HandleOverlayActiveChanged(service.IsOverlayActive());
    }

    void StoreOverlayPauseLink::Unbind()
    {
        if (m_Service)
        {
            m_Service->OnOverlayActiveChanged().Remove(this, &StoreOverlayPauseLink::HandleOverlayActiveChanged);
            m_Service = nullptr;
        }
        HandleOverlayActiveChanged(false);
        m_PauseState = nullptr;
    }

    void StoreOverlayPauseLink::HandleOverlayActiveChanged(bool bActive)
    {
        if (!m_PauseState || bActive == m_bPushed)
        {
            return;
        }

        // Push と Pop はその場で変更を通知するため、通知先からの再入に備えて先に状態を更新する。
        m_bPushed = bActive;
        if (bActive)
        {
            if (!m_PauseState->Push(Core::Engine::EPauseReason::Dialog))
            {
                m_bPushed = false;
            }
        }
        else
        {
            m_PauseState->Pop(Core::Engine::EPauseReason::Dialog);
        }
    }
}
