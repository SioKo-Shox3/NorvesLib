// 個体の脳を AI モジュールに登録し、行動の対象と好感の基準値を設定する。
#include "AI/Behavior/AnimalBrainComponent.h"

#include "AI/AIModule.h"
#include "AI/Behavior/AnimalBrainState.h"
#include "AI/Behavior/BehaviorJson.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::AI
{
    namespace
    {
        AIModule* Module()
        {
            return dynamic_cast<AIModule*>(FindAIModule(Core::Module::GetModuleRegistry()));
        }

        // 外した対象の情報で行動が遷移しないよう、このスロットの記録だけを消す。
        void ClearTargetKeys(Blackboard& board, const BrainTargetSlot& target)
        {
            board.Remove(target.KeyVisible);
            board.Remove(target.KeyStrength);
            board.Remove(target.KeyAwareness);
            board.Remove(target.KeyLastKnownPos);
            board.Remove(target.KeyHasLastKnownPos);
            board.Remove(target.KeySinceSeconds);
            board.Remove(target.KeyDistance);
            board.Remove(target.KeySpeed);
            board.Remove(target.KeyApproachSpeed);
            board.Remove(target.KeyStillSeconds);
            board.Remove(target.KeyEntity);
        }
    } // namespace

    IMPLEMENT_CLASS(AnimalBrainComponent, Core::Component::Component)

    AnimalBrainComponent::AnimalBrainComponent()
        : m_State(Core::Container::MakeUnique<AnimalBrainState>())
    {
    }

    AnimalBrainComponent::~AnimalBrainComponent()
    {
        Unregister();
    }

    void AnimalBrainComponent::Initialize()
    {
        Component::Initialize();
        if (m_State->bRegistered)
        {
            return;
        }
        SyncArchetypeName();
        if (auto* module = Module())
        {
            module->RegisterBrain(*this);
        }
    }

    void AnimalBrainComponent::Unregister()
    {
        if (m_State->bRegistered)
        {
            if (auto* module = Module())
            {
                module->UnregisterBrain(*this);
            }
        }
    }

    void AnimalBrainComponent::EndPlay()
    {
        Unregister();
        Component::EndPlay();
    }

    void AnimalBrainComponent::Finalize()
    {
        Unregister();
        Component::Finalize();
    }

    bool AnimalBrainComponent::SyncArchetypeName()
    {
        if (m_State->ArchetypeName == ArchetypeName.Get())
        {
            return false;
        }
        m_State->ArchetypeName = ArchetypeName.Get();
        return true;
    }

    void AnimalBrainComponent::OnPropertyApplied(const Core::ClassProperty& property)
    {
        Component::OnPropertyApplied(property);
        if (&property == s_PropertyPtr_ArchetypeName && SyncArchetypeName() && m_State->bRegistered)
        {
            if (auto* module = Module())
            {
                module->ReloadBrain(*this);
            }
        }
    }

    bool AnimalBrainComponent::ReloadArchetype()
    {
        if (!m_State->bRegistered)
        {
            return false;
        }
        SyncArchetypeName();
        auto* module = Module();
        return module && module->ReloadBrain(*this);
    }

    bool AnimalBrainComponent::SetTarget(Core::Identity slot, Core::EntityHandle entity)
    {
        if (!BehaviorJson::IsValidName(slot.GetView()))
        {
            return false;
        }

        for (auto& target : m_State->Targets)
        {
            if (target.Slot == slot)
            {
                if (target.Entity != entity)
                {
                    ClearTargetKeys(m_State->Board, target);
                    target = MakeBrainTargetSlot(slot, entity);
                }
                return true;
            }
        }
        if (m_State->Targets.size() >= kMaxBrainTargets)
        {
            return false;
        }
        m_State->Targets.push_back(MakeBrainTargetSlot(slot, entity));
        return true;
    }

    void AnimalBrainComponent::ClearTarget(Core::Identity slot)
    {
        auto& targets = m_State->Targets;
        for (auto it = targets.begin(); it != targets.end(); ++it)
        {
            if (it->Slot == slot)
            {
                ClearTargetKeys(m_State->Board, *it);
                targets.erase(it);
                return;
            }
        }
    }

    void AnimalBrainComponent::SetAffinityBaseline(const AffinityValues& values)
    {
        m_State->Affinity.Reset(values);
        m_State->BaselineOverride = m_State->Affinity.Get();
        m_State->bHasBaselineOverride = true;
        if (m_State->Archetype)
        {
            m_State->Mapped = m_State->Archetype->AffinityMap.Evaluate(m_State->BaselineOverride);
        }
    }

    AffinityValues AnimalBrainComponent::GetAffinity() const
    {
        return m_State->Affinity.Get();
    }

    const AnimalExpressionState& AnimalBrainComponent::GetExpression() const
    {
        return m_State->ExpressionOut;
    }

    Core::Container::String AnimalBrainComponent::GetCurrentStateName() const
    {
        return m_State->Machine.GetCurrentStateName();
    }

    const Blackboard& AnimalBrainComponent::GetBlackboard() const
    {
        return m_State->Board;
    }

    bool AnimalBrainComponent::IsArchetypeLoaded() const
    {
        return m_State->bLoaded;
    }

    bool AnimalBrainComponent::IsRegisteredToModule() const
    {
        return m_State->bRegistered;
    }
} // namespace NorvesLib::Modules::AI
