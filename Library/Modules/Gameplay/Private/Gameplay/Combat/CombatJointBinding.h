// 戦闘判定の関節名を遅延解決し、スケールを除いた姿勢を読み取る。
#pragma once

#include "Container/PointerTypes.h"
#include "Gameplay/Combat/CombatJoint.h"
#include "Math/Transform.h"
#include "Text/IdentityPool.h"

namespace NorvesLib::Core
{
    class Entity;
    class SkeletalAssetResource;
    class SkeletonResource;
}

namespace NorvesLib::Modules::Gameplay::Combat
{
    struct CombatRuntimeDiagnostics;

    struct CombatJointBindingState
    {
        Core::Identity JointName;
        int32_t JointIndex = -1;
        Core::Container::TWeakPtr<Core::SkeletalAssetResource> Asset;
        Core::Container::TWeakPtr<Core::SkeletonResource> Skeleton;
    };

    // 行ベクトルの世界行列の位置と、上 3x3 の基底を表す四元数から CombatPose 用の変換を作る。
    // CombatPose は四元数で点を回すため、基底を転置した向き（共役）にする。
    // 四元数の長さが有限でないか 0 に近い場合は、出力を変更せず false を返す。
    bool MakeCombatTransformFromRowVectorBasis(const Math::Vector3& translation,
                                              const Math::Quaternion& rowVectorBasis,
                                              Math::Transform& out);

    // 姿勢の自動評価はしない。失敗時は出力を変更せず false を返す。
    bool ResolveJointPose(Core::Entity& binding, Core::Identity jointName,
                          Core::Container::TSharedPtr<CombatJointBindingState>& state,
                          const CombatJointInfluenceThreshold& threshold,
                          CombatRuntimeDiagnostics& diagnostics, Math::Transform& out);
} // namespace NorvesLib::Modules::Gameplay::Combat
