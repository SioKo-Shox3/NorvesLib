// 四足の嗅ぐ操作と、経路の匂いを追う鼻の視線を管理する。
#pragma once

#include "AI/Scent/ScentSniffState.h"
#include "AI/Scent/ScentTrailService.h"
#include "Component/Component.h"
#include "Gameplay/Scent/ScentNavTrailRequest.h"

namespace NorvesLib::Core::Input
{
    class InputMapper;
}

namespace Game::Gameplay::Scent
{
    class ScentSniffComponent : public NorvesLib::Core::Component::Component
    {
        REFLECTION_CLASS(ScentSniffComponent, NorvesLib::Core::Component::Component)

    public:
        ScentSniffComponent();
        void Initialize() override;
        void Enable() override;
        void Disable() override;
        void EndPlay() override;
        void Finalize() override;
        void OnEcsRowDetaching() override;
        static void RegisterTick(NorvesLib::Core::World& world);

        void BindInput(NorvesLib::Core::Input::InputMapper* mapper);
        void SetNoseSource(NorvesLib::Core::Entity* pose);
        void SetNavDestination(const NorvesLib::Math::Vector3& goal,
                               const NorvesLib::Core::Container::String& destinationKey);
        void ClearNavDestination();
        const AI::ScentSniffState& GetSniffState() const { return m_State; }
        const AI::ScentQueryResult& GetLastQuery() const { return m_LastQuery; }
        float GetDisplayIntensity() const;
        /// 台本から嗅ぎ始める。待機中なら嗅ぎ始めて真を返す。
        bool RequestSniff();

    private:
        void TickInputGroup(float dt);
        void AdvanceSniff(float dt);
        void ClearScentDisplay();
        void OnSniffStarted();
        void OnSniffEnded();
        void QueryTrail();
        void SetNoseTarget(const NorvesLib::Math::Vector3* position);
        void ResetNavRequest();
        void ResetSniff();

        NorvesLib::Core::Input::InputMapper* m_Input = nullptr;
        uint64_t m_NoseSourceId = 0;
        AI::ScentSniffState m_State;
        AI::ScentQueryResult m_LastQuery;
        bool m_HasSubmittedDisplay = false;
        ScentNavTrailRequest m_NavRequest;
        NorvesLib::Math::Vector3 m_Goal{};
        NorvesLib::Core::Container::String m_DestinationKey;
        bool m_HasDestination = false;
        double m_FixedRemainder = 0.0;
        double m_MaintenanceElapsed = 0.0;
    };
}
