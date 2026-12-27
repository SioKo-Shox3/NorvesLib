// 動物の行動設定と対象を保持し、判断の結果をゲームに公開する。
#pragma once

#include "AI/Behavior/AnimalExpressionState.h"
#include "AI/Behavior/Blackboard.h"
#include "Component/Component.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"

namespace NorvesLib::Modules::AI
{
    struct AnimalBrainState;

    /// GameThread 専用。所有者から外れるときに登録を解除し、以後の判断結果を破棄する。
    /// AI モジュールが状態を保持し、部品の終了時、固定ステップ中、またはリセット時に行動を終了する。
    class AnimalBrainComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(AnimalBrainComponent, Core::Component::Component)

    public:
        AnimalBrainComponent();
        ~AnimalBrainComponent() override;
        AnimalBrainComponent(const AnimalBrainComponent&) = delete;
        AnimalBrainComponent& operator=(const AnimalBrainComponent&) = delete;

        /// AI/Archetypes/<名前>.json の名前。空にすると行動を終了する。
        /// 直接代入した名前は次の固定ステップで判断の前に読み直す。
        PROPERTY(Core::Container::String, ArchetypeName)

    public:
        void Initialize() override;
        void BeginPlay() override;
        void EndPlay() override;
        void Finalize() override;
        void OnPropertyApplied(const Core::ClassProperty& property) override;

        /// GameThread 専用。登録前から対象を割り当てられる。名前が不正な場合と新規の枠がない場合は false。
        bool SetTarget(Core::Identity slot, Core::EntityHandle entity);
        /// GameThread 専用。対象を外し、そのスロットの知覚と移動の記録を黒板から消す。
        void ClearTarget(Core::Identity slot);
        /// GameThread 専用。好感の基準値と現在値を 0〜1 に収めて設定し、次の読み込みにも使う。
        void SetAffinityBaseline(const AffinityValues& values);

        /// GameThread 専用。現在の好感を返す。
        AffinityValues GetAffinity() const;
        /// GameThread 専用。直近の表情と姿勢を参照する。
        const AnimalExpressionState& GetExpression() const;
        /// GameThread 専用。現在の状態名を返す。行動の開始前は空文字列。
        Core::Container::String GetCurrentStateName() const;
        /// GameThread 専用。行動の判断に使う黒板を参照する。
        const Blackboard& GetBlackboard() const;
        /// GameThread 専用。アーキタイプを読み込み、行動を構築できたかを返す。
        bool IsArchetypeLoaded() const;
        /// GameThread 専用。AI モジュールに登録されているかを返す。
        bool IsRegisteredToModule() const;
        /// GameThread 専用。未登録なら false。登録中の個体を初期状態から作り直す。
        /// 行動の呼び出し中は名前が空でも再読込を予約して true を返す。予約の適用中に届いた分は次の固定ステップで処理する。
        /// その場で読み直す場合は成功すると true、名前が空で行動を終了した場合や読み込みに失敗した場合は false。
        bool ReloadArchetype();

    protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;

    private:
        friend class AIModule;
        friend class BrainSystem;
        AnimalBrainState& GetState() { return *m_State; }
        bool SyncArchetypeName();
        void Register();
        void Detach();
        void Unregister();

        Core::Container::TSharedPtr<AnimalBrainState> m_State;
        bool m_bRegisterOnAttach = false;
        bool m_bFinalizing = false;
    };
} // namespace NorvesLib::Modules::AI
