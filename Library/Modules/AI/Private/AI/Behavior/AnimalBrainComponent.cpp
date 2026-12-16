// 個体の脳を AI モジュールに登録し、行動の対象と好感の基準値を設定する。
#include "AI/Behavior/AnimalBrainComponent.h"

#include "AI/AIModule.h"
#include "AI/Behavior/AnimalBrainState.h"
#include "AI/Behavior/BehaviorJson.h"
#include "Module/ModuleRegistry.h"
#include "Object/Entity.h"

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
        : m_State(Core::Container::MakeShared<AnimalBrainState>())
    {
    }

    AnimalBrainComponent::~AnimalBrainComponent()
    {
        Unregister();
    }

    void AnimalBrainComponent::Initialize()
    {
        Component::Initialize();
        Register();
    }

    void AnimalBrainComponent::Register()
    {
        auto* owner = GetOwner();
        if (m_State->bRegistered || !owner || IsPendingDestroy())
        {
            return;
        }
        // World 内で作成予約中の行を取り消しても、行の切り離し通知は来ない。
        // World 外の未初期化の所有者も Finalize で部品に通知しないため、木に入るまで待つ。
        if (owner->GetWorld() ? GetEcsEntity().IsNull() : !owner->HasFlag(Core::OF_Initialized))
        {
            m_bRegisterOnAttach = true;
            return;
        }
        m_bRegisterOnAttach = false;
        SyncArchetypeName();
        if (auto* module = Module())
        {
            module->RegisterBrain(*this);
        }
    }

    void AnimalBrainComponent::BeginPlay()
    {
        Component::BeginPlay();
        // World の外ですでに登録された部分木も、行の作成が保留された間は登録を外す。
        const auto* owner = GetOwner();
        if (m_State->bRegistered && GetEcsEntity().IsNull() && owner && owner->GetWorld())
        {
            Detach();
        }
    }

    void AnimalBrainComponent::OnEcsRowAttached()
    {
        Component::OnEcsRowAttached();
        if (m_bRegisterOnAttach && HasFlag(Core::OF_Initialized))
        {
            Register();
        }
    }

    void AnimalBrainComponent::OnEcsRowDetaching()
    {
        Detach();
        Component::OnEcsRowDetaching();
    }

    void AnimalBrainComponent::OnRemovingFromOwnerOutsideWorld()
    {
        Detach();
        Component::OnRemovingFromOwnerOutsideWorld();
    }

    void AnimalBrainComponent::Detach()
    {
        if (m_State->bRegistered)
        {
            if (auto* module = Module())
            {
                module->DetachBrain(*this);
                m_bRegisterOnAttach = true;
            }
        }
    }

    void AnimalBrainComponent::Unregister()
    {
        m_bRegisterOnAttach = false;
        if (m_State->bRegistered || m_State->bExitPending)
        {
            if (auto* module = Module())
            {
                module->UnregisterBrain(*this);
            }
        }
    }

    void AnimalBrainComponent::EndPlay()
    {
        Component::EndPlay();
        if (!m_bFinalizing)
        {
            Unregister();
        }
    }

    void AnimalBrainComponent::Finalize()
    {
        // 基底の Finalize も EndPlay を呼ぶ。Exit が部品ごと所有者を削除し得るので、最後に一度だけ解除する。
        m_bFinalizing = true;
        Component::Finalize();
        m_bFinalizing = false;
        Unregister();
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
