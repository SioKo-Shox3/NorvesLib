// 親を優先して遷移を選び、各段の更新の先頭で保留中の要求を適用する。
#include "AI/Behavior/BehaviorMachine.h"

#include "AI/Behavior/BehaviorFactoryRegistry.h"
#include "AI/Behavior/BehaviorMachineDefinition.h"
#include "GameMode/TStateMachine.h"
#include "Logging/LogMacros.h"
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::AI
{
    using Core::Container::MakeUnique;
    using Core::Container::String;
    using Core::Container::TSharedPtr;
    using Core::Container::TUniquePtr;
    using Core::Container::VariableArray;

    struct BehaviorMachine::Runtime
    {
        enum class BehaviorStateId : uint16_t {};

        struct MachineContext
        {
            Runtime& Owner;
            BrainContext& Brain;
            BehaviorOutput Output{};
        };

        using Machine = Core::GameMode::TStateMachine<MachineContext, BehaviorStateId, 4, kMaxBehaviorStatesPerLevel>;

        struct Leaf
        {
            TUniquePtr<IBehavior> Action;
            Core::Identity TargetSlot;
        };

        TSharedPtr<const BehaviorMachineDefinition> Definition;
        Machine Parent;
        TUniquePtr<Machine> Child;
        Core::Identity ResumeParentName;
        Core::Identity ResumeChildName;
        int32_t ResumeChild = -1;
        size_t RetiredChildRejections = 0;

        // 親ごとに、自身の行動または子の行動を定義順に並べる。構築後は配列を変更しない。
        VariableArray<Leaf> Leaves;
        size_t FirstLeaf[kMaxBehaviorStatesPerLevel]{};
        Leaf* ActiveLeaf = nullptr;
        float TimeInState = 0.0f;

        uint16_t ParentIndex() const { return static_cast<uint16_t>(Parent.GetCurrentState()); }

        bool Prepare(TSharedPtr<const BehaviorMachineDefinition> definition,
                     const BehaviorFactoryRegistry& registry, String& error)
        {
            if (!definition || definition->States.size() > kMaxBehaviorStatesPerLevel ||
                definition->InitialState >= definition->States.size())
            {
                error = "親の状態数または初期状態が不正です";
                return false;
            }

            Definition = std::move(definition);
            for (size_t i = 0; i < Definition->States.size(); ++i)
            {
                const auto& parent = Definition->States[i];
                const auto id = static_cast<BehaviorStateId>(i);
                FirstLeaf[i] = Leaves.size();
                if (parent.Children.empty())
                {
                    if (!AddLeaf(registry, parent, nullptr, error))
                    {
                        return false;
                    }
                    Parent.RegisterState(id, {EnterLeaf, UpdateLeaf, ExitLeaf});
                    continue;
                }

                if (parent.Children.size() > kMaxBehaviorStatesPerLevel || parent.InitialChild >= parent.Children.size())
                {
                    error = String("状態 ") + parent.Name + " の子の状態数または初期状態が不正です";
                    return false;
                }
                for (const auto& child : parent.Children)
                {
                    if (!AddLeaf(registry, parent, &child, error))
                    {
                        return false;
                    }
                }
                Parent.RegisterState(id, {EnterParent, UpdateParent, ExitParent});
            }
            return true;
        }

        bool AddLeaf(const BehaviorFactoryRegistry& registry, const BehaviorParentDef& parent,
                     const BehaviorLeafDef* child, String& error)
        {
            const auto name = child ? child->Behavior : parent.Behavior;
            auto action = registry.Create(name);
            if (!action)
            {
                const auto path = child ? parent.Name + "/" + child->Name : parent.Name;
                error = String("状態 ") + path + " の行動 " + name.ToString() +
                        (registry.Contains(name) ? " を生成できませんでした" : " が登録されていません");
                return false;
            }
            Leaves.push_back({std::move(action), child ? child->TargetSlot : parent.TargetSlot});
            return true;
        }

        static void EnterParent(Machine& machine, MachineContext& context)
        {
            auto& owner = context.Owner;
            const auto& parent = owner.Definition->States[static_cast<size_t>(machine.GetCurrentState())];
            owner.Child = MakeUnique<Machine>();
            for (size_t i = 0; i < parent.Children.size(); ++i)
            {
                owner.Child->RegisterState(static_cast<BehaviorStateId>(i), {EnterLeaf, UpdateLeaf, ExitLeaf});
            }
            // 再読み込みで復元する子は最初の一度だけ使い、次にこの親に入るときは初期の子から始める。
            const int32_t initial = owner.ResumeChild >= 0 ? owner.ResumeChild : parent.InitialChild;
            owner.ResumeChild = -1;
            owner.Child->Start(static_cast<BehaviorStateId>(initial));
        }

        static void UpdateParent(Machine&, MachineContext& context, float dt)
        {
            context.Owner.Child->Update(context, dt);
        }

        static void ExitParent(Machine& machine, MachineContext& context)
        {
            auto& owner = context.Owner;
            owner.Child->Shutdown(context);
            // 停止時は親の現在状態が解除済み。子の Update が戻るまで子も親と一緒に残す。
            if (machine.HasCurrentState())
            {
                owner.RetiredChildRejections += owner.Child->GetRejectedRequestCount();
                owner.Child.reset();
            }
        }

        IBehavior& BindLeaf(BrainContext& brain) const
        {
            brain.TargetSlot = ActiveLeaf->TargetSlot;
            brain.TimeInState = TimeInState;
            return *ActiveLeaf->Action;
        }

        static void EnterLeaf(Machine& machine, MachineContext& context)
        {
            auto& owner = context.Owner;
            const size_t offset = owner.Child ? static_cast<size_t>(machine.GetCurrentState()) : 0;
            owner.ActiveLeaf = &owner.Leaves[owner.FirstLeaf[owner.ParentIndex()] + offset];
            owner.ResumeParentName = {};
            owner.ResumeChildName = {};
            owner.TimeInState = 0.0f;
            owner.BindLeaf(context.Brain).Enter(context.Brain);
        }

        static void UpdateLeaf(Machine&, MachineContext& context, float dt)
        {
            context.Owner.TimeInState += dt;
            context.Output = context.Owner.BindLeaf(context.Brain).Update(context.Brain);
        }

        static void ExitLeaf(Machine&, MachineContext& context)
        {
            // Shutdown では Exit の前に現在状態が解除されるため、入ったときの葉を使う。
            context.Owner.BindLeaf(context.Brain).Exit(context.Brain);
            context.Owner.ActiveLeaf = nullptr;
        }

        static bool RequestTransition(Machine& machine, const VariableArray<BehaviorTransitionDef>& transitions,
                                      const Blackboard& board)
        {
            if (!machine.HasCurrentState())
            {
                return false;
            }
            const auto current = static_cast<uint16_t>(machine.GetCurrentState());
            for (const auto& transition : transitions)
            {
                if ((transition.From == current || transition.From == kAnyBehaviorState) &&
                    transition.To != current && transition.When.Evaluate(board))
                {
                    machine.RequestChange(static_cast<BehaviorStateId>(transition.To));
                    return true;
                }
            }
            return false;
        }

        void RequestByName(Core::Identity name)
        {
            if (Child)
            {
                const int32_t child = Definition->FindChild(ParentIndex(), name);
                if (child >= 0)
                {
                    Child->RequestChange(static_cast<BehaviorStateId>(child));
                    return;
                }
            }
            const int32_t parent = Definition->FindState(name);
            if (parent >= 0)
            {
                Parent.RequestChange(static_cast<BehaviorStateId>(parent));
                return;
            }
            NORVES_LOG_WARNING("AI", "遷移先の状態「%s」が見つからないため、要求を破棄しました。", name.ToString().c_str());
        }
    };

    BehaviorMachine::BehaviorMachine() = default;
    // TStateMachine は破棄時にコールバックを呼ばず、判断材料への参照も保持しない。
    BehaviorMachine::~BehaviorMachine() = default;

    bool BehaviorMachine::Build(TSharedPtr<const BehaviorMachineDefinition> definition,
                                const BehaviorFactoryRegistry& registry, String& error)
    {
        if (IsBuilt())
        {
            error = "構築済みの状態機械には Rebuild を使ってください";
            return false;
        }
        auto next = MakeUnique<Runtime>();
        if (!next->Prepare(std::move(definition), registry, error))
        {
            return false;
        }
        next->Parent.Start(static_cast<Runtime::BehaviorStateId>(next->Definition->InitialState));
        m_Runtime = std::move(next);
        return true;
    }

    bool BehaviorMachine::Rebuild(TSharedPtr<const BehaviorMachineDefinition> definition,
                                  const BehaviorFactoryRegistry& registry, BrainContext& context, String& error)
    {
        auto next = MakeUnique<Runtime>();
        if (!next->Prepare(std::move(definition), registry, error))
        {
            return false;
        }
        // Start は要求を積むだけなので、次の Step までに再び読み込むときは復元予定の名前を使う。
        Core::Identity parentName;
        Core::Identity childName;
        if (m_Runtime)
        {
            parentName = m_Runtime->Parent.HasCurrentState() ? GetCurrentParentName() : m_Runtime->ResumeParentName;
            childName = m_Runtime->Child && m_Runtime->Child->HasCurrentState()
                            ? GetCurrentChildName()
                            : m_Runtime->ResumeChildName;
        }
        Shutdown(context);

        const auto& def = *next->Definition;
        const int32_t parent = parentName.IsValid() ? def.FindState(parentName) : -1;
        if (parent >= 0)
        {
            next->ResumeParentName = parentName;
            if (childName.IsValid())
            {
                next->ResumeChild = def.FindChild(static_cast<uint16_t>(parent), childName);
                if (next->ResumeChild >= 0)
                {
                    next->ResumeChildName = childName;
                }
            }
        }
        next->Parent.Start(static_cast<Runtime::BehaviorStateId>(parent >= 0 ? parent : def.InitialState));
        m_Runtime = std::move(next);
        return true;
    }

    BehaviorOutput BehaviorMachine::Step(BrainContext& context, float dt)
    {
        if (m_bStepping || !m_Runtime)
        {
            return {};
        }
        m_bStepping = true;
        auto& runtime = *m_Runtime;
        const auto& def = *runtime.Definition;
        context.DeltaSeconds = std::isfinite(dt) && dt >= 0.0f ? dt : 0.0f;
        if (context.Board)
        {
            const bool bParentRequested = Runtime::RequestTransition(runtime.Parent, def.Transitions, *context.Board);
            if (!bParentRequested && runtime.Child)
            {
                const auto& parent = def.States[runtime.ParentIndex()];
                Runtime::RequestTransition(*runtime.Child, parent.Transitions, *context.Board);
            }
        }

        Runtime::MachineContext machineContext{runtime, context};
        runtime.Parent.Update(machineContext, context.DeltaSeconds);
        if (m_Runtime.get() == &runtime && context.HasStateRequest())
        {
            runtime.RequestByName(context.GetStateRequest());
        }
        context.ClearStateRequest();

        const auto output = machineContext.Output;
        m_RetiredRuntimes.clear();
        m_bStepping = false;
        return output;
    }

    void BehaviorMachine::Shutdown(BrainContext& context)
    {
        if (m_Runtime)
        {
            // Exit から再び呼ばれても、停止中の状態や新しく作った状態を二重に外さない。
            auto runtime = std::move(m_Runtime);
            Runtime::MachineContext machineContext{*runtime, context};
            runtime->Parent.Shutdown(machineContext);
            context.ClearStateRequest();
            if (m_bStepping)
            {
                m_RetiredRuntimes.push_back(std::move(runtime));
            }
        }
    }

    String BehaviorMachine::GetCurrentStateName() const
    {
        if (!m_Runtime || !m_Runtime->Parent.HasCurrentState())
        {
            return {};
        }
        const auto& parent = m_Runtime->Definition->States[m_Runtime->ParentIndex()];
        const auto& child = m_Runtime->Child;
        return child && child->HasCurrentState()
                   ? parent.Name + "/" + parent.Children[static_cast<size_t>(child->GetCurrentState())].Name
                   : parent.Name;
    }

    Core::Identity BehaviorMachine::GetCurrentParentName() const
    {
        return m_Runtime && m_Runtime->Parent.HasCurrentState()
                   ? m_Runtime->Definition->States[m_Runtime->ParentIndex()].NameId
                   : Core::Identity{};
    }

    Core::Identity BehaviorMachine::GetCurrentChildName() const
    {
        if (!m_Runtime || !m_Runtime->Child || !m_Runtime->Child->HasCurrentState())
        {
            return {};
        }
        const auto& parent = m_Runtime->Definition->States[m_Runtime->ParentIndex()];
        return parent.Children[static_cast<size_t>(m_Runtime->Child->GetCurrentState())].NameId;
    }

    float BehaviorMachine::GetTimeInState() const
    {
        return m_Runtime ? m_Runtime->TimeInState : 0.0f;
    }

    size_t BehaviorMachine::GetRejectedRequestCount() const
    {
        if (!m_Runtime)
        {
            return 0;
        }
        return m_Runtime->Parent.GetRejectedRequestCount() + m_Runtime->RetiredChildRejections +
               (m_Runtime->Child ? m_Runtime->Child->GetRejectedRequestCount() : 0);
    }
} // namespace NorvesLib::Modules::AI
