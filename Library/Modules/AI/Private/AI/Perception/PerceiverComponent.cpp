// 知覚者を AI モジュールに登録し、所有 Entity の知覚の記憶を引く。
#include "AI/Perception/PerceiverComponent.h"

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

    IMPLEMENT_CLASS(PerceiverComponent, Core::Component::Component)

    PerceiverComponent::PerceiverComponent()
    {
        ArchetypePath = "";
        EyeHeight = 0.7f;
        FieldOfViewDegrees = 120.0f;
        VisionSensitivity = 1.0f;
        HearingSensitivity = 1.0f;
        SmellSensitivity = 1.0f;
        UpdateHz = 8.0f;
    }

    PerceiverComponent::~PerceiverComponent()
    {
        Unregister();
    }

    void PerceiverComponent::Initialize()
    {
        Component::Initialize();
        if (auto* module = Module())
        {
            module->RegisterPerceiver(*this);
        }
    }

    void PerceiverComponent::Unregister()
    {
        if (m_bRegistered)
        {
            if (auto* module = Module())
            {
                module->UnregisterPerceiver(*this);
            }
        }
    }

    void PerceiverComponent::EndPlay()
    {
        Unregister();
        Component::EndPlay();
    }

    void PerceiverComponent::Finalize()
    {
        Unregister();
        Component::Finalize();
    }

    const PerceptionMemory* PerceiverComponent::GetMemory() const
    {
        if (!m_bRegistered || !GetOwner())
        {
            return nullptr;
        }
        const auto* module = Module();
        return module ? module->GetPerception().FindMemory(GetOwnerId()) : nullptr;
    }
}
