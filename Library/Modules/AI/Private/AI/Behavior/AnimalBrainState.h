// ゲームスレッドで個体ごとに保持する判断の状態と対象の情報を定義する。
#pragma once

#include "AI/Behavior/AnimalArchetype.h"
#include "AI/Behavior/BehaviorMachine.h"
#include "AI/Behavior/ExpressionDriver.h"

namespace NorvesLib::Core
{
    class Entity;
}

namespace NorvesLib::Modules::AI
{
    inline constexpr uint32_t kMaxBrainTargets = 4;

    struct BrainTargetSlot
    {
        Core::Identity Slot;
        Core::EntityHandle Entity;

        // スロットを割り当てるときに黒板のキーを一度だけ作る。
        Core::Identity KeyVisible, KeyStrength, KeyAwareness, KeyLastKnownPos, KeyHasLastKnownPos, KeySinceSeconds;
        Core::Identity KeyDistance, KeySpeed, KeyApproachSpeed, KeyStillSeconds, KeyEntity;

        // 前回の観測時の位置と距離から、対象の速さと接近速度を求める。
        Math::Vector3 PreviousPosition;
        bool bHasPreviousPosition = false;
        bool bPreviouslyVisible = false; ///< 前回の観測で対象が見えていたか。
        float PreviousDistance = -1.0f; ///< 前回の観測時点での自分と対象の水平距離（m）。不明なら −1。
        uint32_t PreviousUpdateCount = 0;
        double PreviousObservationTime = 0.0; ///< 前回の観測時刻（BrainSystem と同じ時計での秒数）。
        BrainTargetView View;
    };

    BrainTargetSlot MakeBrainTargetSlot(Core::Identity slot, Core::EntityHandle entity);

    /// 部品が状態を持つ。切り離すときに所有者への参照を消し、BrainSystem が
    /// Exit と、その時点で実行中の行動の呼び出しがすべて終わるまで状態を保持する。
    struct AnimalBrainState
    {
        Core::Entity* Owner = nullptr;
        uint64_t OwnerObjectId = 0;

        // 切り離した後の Exit では所有者を参照できないため、取り外す直前の値を渡す。
        Core::EntityHandle ExitSelf;
        Math::Vector3 ExitPosition;
        Math::Vector3 ExitForward;
        bool bExitPending = false;

        Core::Container::String ArchetypeName;
        Core::Container::TSharedPtr<const AnimalArchetype> Archetype;
        uint32_t ArchetypeGeneration = 0;
        bool bRegistered = false;
        bool bLoaded = false;
        bool bLoadFailed = false;
        bool bReloadPending = false;
        bool bReloadNextStep = false; ///< 予約の適用中に届いた再読込。

        Blackboard Board;
        Core::Container::VariableArray<BrainTargetSlot> Targets;
        AffinityState Affinity;
        AffinityValues BaselineOverride;
        bool bHasBaselineOverride = false;
        AffinityMapOutput Mapped;
        BehaviorMachine Machine;
        BehaviorOutput LastOutput;
        ExpressionDriver Expression;
        AnimalExpressionState ExpressionOut;
        Core::Identity RequestedStanceClip;
        uint64_t AnimatorChildId = 0; ///< Animator を持つ子の ObjectId。
        uint64_t AnimatorId = 0; ///< 姿勢を要求した Animator の部品番号。
        int32_t AppliedLookPriority = -1; ///< Animator に視線を登録した優先度。未登録は -1。
        NorvesLib::Random::RandomStream Rng;
        double NextDecisionTime = 0.0;
        double LastDecisionTime = -1.0;
        bool bDecisionScheduled = false; ///< 判断の時刻を決めたか。読み込み直すと false に戻る。

        // 操舵への要求は前回受理された内容と変わったときだけ出し直す。
        bool bHasAppliedRequest = false;
        bool bWarnedSteeringRejected = false;
        uint64_t AppliedAgentId = 0; ///< 操舵要求を受理した部品の番号。
        uint32_t AppliedRevision = 0; ///< 受理された操舵の要求の版（SteeringRequest::Revision）。
        EBehaviorGoalKind AppliedKind = EBehaviorGoalKind::Idle;
        Core::EntityHandle AppliedEntity;
        Math::Vector3 AppliedGoal;
        float AppliedMin = 0.0f;
        float AppliedMax = 0.0f;
        float AppliedStopRadius = 0.0f;
        float BaseMaxSpeed = 0.0f; ///< 行動による倍率を掛ける前の最高速度（m/s）。
    };
} // namespace NorvesLib::Modules::AI
