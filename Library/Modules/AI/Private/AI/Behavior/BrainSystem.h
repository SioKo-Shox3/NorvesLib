// 個体の脳を登録し、アーキタイプの読み込みと固定ステップの処理を管理する。
#pragma once

#include "AI/Behavior/AnimalBrainState.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::AI
{
    class AnimalBrainComponent;
    class IPerceptionService;

    /// ゲームスレッド専用。キャッシュと行動の登録表は BrainSystem より長く保持する。
    class BrainSystem
    {
    public:
        BrainSystem(AnimalArchetypeCache& archetypes, const BehaviorFactoryRegistry& behaviors);
        BrainSystem(const BrainSystem&) = delete;
        BrainSystem& operator=(const BrainSystem&) = delete;

        /// 登録時には行動の読み込みや終了を行わない。
        void Register(AnimalBrainComponent& brain, Core::Entity& owner);
        /// 所有者が有効なうちに登録と出力を取り消し、行動の終了を予約する。
        void Detach(AnimalBrainState& state);
        /// 部品の終了時は、切り離し済みの行動もその場で終了する。
        void Unregister(AnimalBrainComponent& brain);
        void Reset();
        uint32_t GetCount() const { return static_cast<uint32_t>(m_States.size()); }
        /// 登録一覧が変わるまで有効。
        Core::Container::Span<AnimalBrainState* const> GetStates() const { return m_States; }

        /// 名前の変更時に初期状態から読み直す。
        bool Reload(AnimalBrainState& state);
        /// 今の状態名と好感を引き継ぎ、読み込みや行動の構築に失敗したファイル数を返す。
        uint32_t ReloadAll();

        void FixedTick(float dt, const Core::World& world, const IPerceptionService& perception);
        void SetMaxDecisionsPerStep(uint32_t limit) { m_MaxDecisionsPerStep = limit == 0 ? 1 : limit; }
        /// 上限で持ち越した判断の延べ件数。同じ個体が再び持ち越された場合も数える。
        uint64_t GetDeferredDecisionCount() const { return m_DeferredDecisionCount; }

    private:
        // 入れ子の Exit で部品が破棄されても、最も外側の呼び出しが戻るまで状態を残す。
        struct BehaviorCalls
        {
            uint32_t Count = 0;
            Core::Container::VariableArray<Core::Container::TSharedPtr<AnimalBrainState>> Retired;
        };

        struct BehaviorScope
        {
            explicit BehaviorScope(BehaviorCalls& calls) : Calls(calls) { ++Calls.Count; }
            ~BehaviorScope()
            {
                if (--Calls.Count == 0)
                {
                    Calls.Retired.clear();
                }
            }
            BehaviorCalls& Calls;
        };

        void Step(float dt, const Core::World& world, const IPerceptionService& perception);
        bool Load(AnimalBrainState& state);
        void ApplyArchetypeToSiblings(AnimalBrainState& state);
        static void RequestReload(AnimalBrainState& state);
        bool ReloadNow(AnimalBrainState& state);
        uint32_t ReloadAllNow();
        void ApplyPendingReloads();
        static void RefreshOwnerId(AnimalBrainState& state);
        static Core::Component::AnimatorComponent* FindAnimator(Core::Entity& owner, uint64_t& childId);
        static void UpdateExpression(AnimalBrainState& state, float dt);
        static void ClearOwnerEffects(AnimalBrainState& state, bool ending);
        static void ShutdownBehavior(AnimalBrainState& state);
        void FinishExit(AnimalBrainState& state);
        void FinishPendingExits();
        bool ValidateOwnerAfterExit(AnimalBrainState& state, const Core::World* world, Core::EntityHandle handle);
        void Unload(AnimalBrainState& state, bool ending);
        void Decide(AnimalBrainState& state, float dt, const Core::World& world, const IPerceptionService& perception);
        void ApplyArchetype(AnimalBrainState& state,
                            const Core::Container::TSharedPtr<const AnimalArchetype>& archetype, uint32_t generation);

        AnimalArchetypeCache& m_Archetypes;
        const BehaviorFactoryRegistry& m_Behaviors;
        // どちらも登録順。解除時は行動を呼ぶ前に両方から同じ添字を外す。
        Core::Container::VariableArray<AnimalBrainComponent*> m_BrainComponents;
        Core::Container::VariableArray<AnimalBrainState*> m_States;
        Core::Container::VariableArray<AnimalBrainState*> m_Due;
        Core::Container::VariableArray<BrainTargetView> m_TargetViews;
        size_t m_NextState = 0; ///< 走査中に手前の登録が外れたら、その分だけ戻す。
        BehaviorCalls m_BehaviorDepth;
        Core::Container::VariableArray<Core::Container::TSharedPtr<AnimalBrainState>> m_PendingExits;
        bool m_bApplyingReloads = false;
        bool m_bReloadAllPending = false;
        bool m_bReloadAllNextStep = false;
        double m_Time = 0.0;
        uint32_t m_MaxDecisionsPerStep = 32;
        uint64_t m_DeferredDecisionCount = 0;
    };
} // namespace NorvesLib::Modules::AI
