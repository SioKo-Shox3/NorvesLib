// 刺激を出すコンポーネントの既定値を設定し、AI モジュールへの登録を管理する。
#include "AI/Perception/StimulusEmitterComponent.h"

#include "AI/AIModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::AI
{
    namespace
    {
        AIModule* Module()
        {
            return dynamic_cast<AIModule*>(FindAIModule(Core::Module::GetModuleRegistry()));
        }
    }

    IMPLEMENT_CLASS(StimulusEmitterComponent, Core::Component::Component)

    StimulusEmitterComponent::StimulusEmitterComponent()
    {
        StandingPointHeights = Math::Vector3(0.3f, 0.6f, 0.9f);
        PronePointHeights = Math::Vector3(0.1f, 0.2f, 0.3f);
        ScentStrength = 1.0f;
        MovementNoiseCoefficient = 1.0f;
    }

    StimulusEmitterComponent::~StimulusEmitterComponent()
    {
        Unregister();
    }

    void StimulusEmitterComponent::Initialize()
    {
        Component::Initialize();
        if (auto* module = Module())
        {
            module->RegisterEmitter(*this);
        }
    }

    void StimulusEmitterComponent::Unregister()
    {
        if (m_bRegistered)
        {
            if (auto* module = Module())
            {
                module->UnregisterEmitter(*this);
            }
        }
    }

    void StimulusEmitterComponent::EndPlay()
    {
        Unregister();
        Component::EndPlay();
    }

    void StimulusEmitterComponent::Finalize()
    {
        Unregister();
        Component::Finalize();
    }
}
