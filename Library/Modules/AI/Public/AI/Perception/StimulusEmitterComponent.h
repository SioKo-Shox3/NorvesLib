// 所有する動物の姿勢と、視覚・聴覚・嗅覚に届く刺激を設定する。
#pragma once

#include "Component/Component.h"
#include "Math/Vector3.h"

namespace NorvesLib::Modules::AI
{
    namespace Perception
    {
        class PerceptionService;
    }

    class StimulusEmitterComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(StimulusEmitterComponent, Core::Component::Component)

    public:
        StimulusEmitterComponent();
        ~StimulusEmitterComponent() override;
        StimulusEmitterComponent(const StimulusEmitterComponent&) = delete;
        StimulusEmitterComponent& operator=(const StimulusEmitterComponent&) = delete;

        PROPERTY(Math::Vector3, StandingPointHeights) // 立った姿勢での可視点 3 つの、所有 Entity の原点からの高さ（m）。
        PROPERTY(Math::Vector3, PronePointHeights) // 伏せた姿勢での可視点 3 つの高さ（m）。
        PROPERTY(float, ScentStrength) // 匂いの源の強さ。0 で無臭。
        PROPERTY(float, MovementNoiseCoefficient) // 動きの騒音の係数。0 で無音。

    public:
        void Initialize() override;
        void EndPlay() override;
        void Finalize() override;
        bool IsRegisteredToModule() const { return m_bRegistered; }

        void SetProne(bool bProne) { m_bProne = bProne; }
        bool IsProne() const { return m_bProne; }

    private:
        friend class AIModule;
        friend class Perception::PerceptionService;
        void Unregister();

        bool m_bRegistered = false;
        bool m_bProne = false;
    };
}
