// 個体の脳を登録し、アーキタイプの読み込みと固定ステップの処理を管理する。
#pragma once

#include "AI/Behavior/AnimalBrainState.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::AI
{
    class IPerceptionService;

    /// ゲームスレッド専用。キャッシュと行動の登録表は BrainSystem より長く保持する。
    class BrainSystem
    {
    public:
        BrainSystem(AnimalArchetypeCache& archetypes, const BehaviorFactoryRegistry& behaviors);
        BrainSystem(const BrainSystem&) = delete;
        BrainSystem& operator=(const BrainSystem&) = delete;

        /// 登録時には読み込まない。状態と所有者を破棄する前に Unregister で外す。
        void Register(AnimalBrainState& state, Core::Entity& owner);
        void Unregister(AnimalBrainState& state);
        void Reset();
        uint32_t GetCount() const { return static_cast<uint32_t>(m_States.size()); }
        /// 登録一覧が変わるまで有効。
        Core::Container::Span<AnimalBrainState* const> GetStates() const { return m_States; }

        bool Load(AnimalBrainState& state);
        void ApplyArchetypeToSiblings(AnimalBrainState& state);
        /// 名前の変更時に初期状態から読み直す。
        bool Reload(AnimalBrainState& state);
        /// 今の状態名と好感を引き継ぎ、読み込みや行動の構築に失敗したファイル数を返す。
        uint32_t ReloadAll();

        void Step(float dt, const Core::World& world, const IPerceptionService& perception);
        void SetMaxDecisionsPerStep(uint32_t limit) { m_MaxDecisionsPerStep = limit == 0 ? 1 : limit; }
        /// 上限で持ち越した判断の延べ件数。同じ個体が再び持ち越された場合も数える。
        uint64_t GetDeferredDecisionCount() const { return m_DeferredDecisionCount; }

    private:
        struct BehaviorScope
        {
            explicit BehaviorScope(uint32_t& depth) : Depth(depth) { ++Depth; }
            ~BehaviorScope() { --Depth; }
            uint32_t& Depth;
        };

        void ApplyPendingReloads();
        static void RefreshOwnerId(AnimalBrainState& state);
        static Core::Component::AnimatorComponent* FindAnimator(Core::Entity& owner, uint64_t& childId);
        static void UpdateExpression(AnimalBrainState& state, float dt);
        static void Unload(AnimalBrainState& state, bool ending);
        void Decide(AnimalBrainState& state, float dt, const Core::World& world, const IPerceptionService& perception);
        void ApplyArchetype(AnimalBrainState& state,
                            const Core::Container::TSharedPtr<const AnimalArchetype>& archetype, uint32_t generation);

        AnimalArchetypeCache& m_Archetypes;
        const BehaviorFactoryRegistry& m_Behaviors;
        Core::Container::VariableArray<AnimalBrainState*> m_States;
        Core::Container::VariableArray<AnimalBrainState*> m_Due;
        Core::Container::VariableArray<BrainTargetView> m_TargetViews;
        size_t m_NextState = 0; ///< 走査中に手前の登録が外れたら、その分だけ戻す。
        uint32_t m_BehaviorDepth = 0;
        bool m_bApplyingReloads = false;
        bool m_bReloadAllPending = false;
        bool m_bReloadAllNextStep = false;
        double m_Time = 0.0;
        uint32_t m_MaxDecisionsPerStep = 32;
        uint64_t m_DeferredDecisionCount = 0;
    };
} // namespace NorvesLib::Modules::AI
