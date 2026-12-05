// 当たりに対応するスキンメッシュ表面を探し、突き立てまたは弾かれを通知する。
#include "Gameplay/Grip/SurfaceStab.h"

#include "Component/SkinnedMeshComponent.h"
#include "Gameplay/Combat/CombatRuntime.h"
#include "Gameplay/Combat/HitboxComponent.h"
#include "Gameplay/Combat/HurtboxSetComponent.h"
#include "Gameplay/Grip/SurfaceAttachComponent.h"
#include "Math/MatrixUtils.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace NorvesLib::Modules::Gameplay::Grip
{
    using Core::Animation::JointTriangleBuckets;
    using Core::Animation::StabMissReason;

    namespace
    {
        // レイの後退量、探索距離、吸着距離は仮の値。
        constexpr float kRayBackoffMeters = 0.3f;
        constexpr float kRayMaxDistanceMeters = 0.9f;
        constexpr float kRayMaxSnapDistanceMeters = 0.08f;
        constexpr size_t kMaxCachedBuckets = 8;

        Math::Vector3 UnitDirection(const Math::Vector3& vector)
        {
            const float length = vector.Length();
            return std::isfinite(length) && length > Math::Constants::EPSILON
                ? vector / length : Math::Vector3::Zero;
        }

        Math::Ray MakeStabRay(const Combat::CombatSweepVolume& volume, const Combat::CombatHitEvent& event)
        {
            const auto& shape = volume.Shape;
            const float s = std::isfinite(event.S) ? std::clamp(event.S, 0.0f, 1.0f) : 1.0f;
            const auto pose = Combat::InterpolateCombatPose(volume.Previous, volume.Current, s);
            const bool bCapsule = shape.Type == Combat::ECombatShapeType::Capsule;
            const auto tip = pose.Position + pose.Rotation * (bCapsule ? shape.PointB : shape.Center);
            auto direction = UnitDirection(event.RelativeVelocity);
            if (direction == Math::Vector3::Zero && bCapsule)
            {
                direction = UnitDirection(pose.Rotation * (shape.PointB - shape.PointA));
            }
            if (direction == Math::Vector3::Zero)
            {
                direction = UnitDirection(event.Normal * -1.0f);
            }
            return {tip - direction * kRayBackoffMeters, direction};
        }

        uint32_t FindFallbackJoint(const JointTriangleBuckets& buckets, Core::Container::Span<const uint32_t> joints,
                                   uint32_t triangleIndex)
        {
            for (const uint32_t joint : joints)
            {
                const auto triangles = buckets.GetTriangles(joint);
                if (!triangles.empty() && std::find(triangles.begin(), triangles.end(), triangleIndex) != triangles.end())
                {
                    return joint;
                }
            }
            return joints[0];
        }
    }

    void SurfaceStab::QueueHit(const Combat::CombatHitEvent& event)
    {
        m_PendingHits.push_back(event);
    }

    void SurfaceStab::Process(Core::World& world, Combat::CombatRuntime& runtime)
    {
        if (!runtime.IsOwnerThread() || m_PendingHits.empty())
        {
            return;
        }

        // 通知の受け手が当たりを追加しても、処理中の当たりの並びに影響させない。
        Core::Container::VariableArray<Combat::CombatHitEvent> hits;
        hits.swap(m_PendingHits);
        for (const auto& event : hits)
        {
            if (event.FrameNumber == runtime.GetFrameNumber())
            {
                ProcessHit(world, runtime, event);
            }
        }
        if (m_PendingHits.empty())
        {
            hits.clear();
            hits.swap(m_PendingHits);
        }
    }

    void SurfaceStab::Reset()
    {
        m_PendingHits.clear();
        m_Buckets.clear();
        m_AllJoints.clear();
    }

    const JointTriangleBuckets* SurfaceStab::FindOrBuildBuckets(const Core::SkinnedMeshResource& mesh,
                                                                uint32_t jointCount)
    {
        // リビジョンはメッシュ間で一意なので、資源へのポインタを保持せずに照合できる。
        for (const auto& buckets : m_Buckets)
        {
            if (buckets.IsBuiltFor(mesh) && buckets.GetJointCount() == jointCount)
            {
                return &buckets;
            }
        }

        JointTriangleBuckets buckets;
        if (!buckets.Build(mesh, jointCount))
        {
            return nullptr;
        }
        if (m_Buckets.size() == kMaxCachedBuckets)
        {
            m_Buckets.erase(m_Buckets.begin());
        }
        m_Buckets.push_back(std::move(buckets));
        return &m_Buckets.back();
    }

    void SurfaceStab::NotifyRejected(SurfaceStabRejectedEvent event, StabMissReason reason) const
    {
        event.MissReason = static_cast<uint8_t>(reason);
        const auto onStabRejected = OnStabRejected;
        onStabRejected.Broadcast(event);
    }

    void SurfaceStab::ProcessHit(Core::World& world, Combat::CombatRuntime& runtime,
                                 const Combat::CombatHitEvent& event)
    {
        const auto& volumes = runtime.GetLastEvaluatedVolumes();
        const auto snapshot = std::find_if(volumes.begin(), volumes.end(),
                                           [&event](const Combat::CombatVolumeSnapshot& candidate)
        {
            return candidate.bHitbox && candidate.RegistrationIndex == event.HitboxIndex;
        });
        if (snapshot == volumes.end() || snapshot->AttackInstanceId != event.AttackInstanceId ||
            snapshot->ProfileId != event.ProfileId || !snapshot->bStab)
        {
            return;
        }

        const auto* hitbox = runtime.FindHitbox(event.HitboxIndex);
        const auto* hurtbox = runtime.FindHurtboxSet(event.HurtboxIndex);
        if (!hitbox || !hurtbox || hitbox->IsPendingDestroy() || hurtbox->IsPendingDestroy())
        {
            return;
        }

        const auto& parts = hurtbox->GetParts();
        const auto part = std::find_if(parts.begin(), parts.end(), [&event](const Combat::HurtboxPart& candidate)
        {
            return candidate.PartId == event.PartId;
        });
        if (part == parts.end() ||
            (static_cast<uint32_t>(part->Flags) & static_cast<uint32_t>(Combat::EHurtboxFlags::Anchorable)) == 0)
        {
            return;
        }

        const auto* propOwner = hitbox->GetOwner();
        const auto* hurtOwner = hurtbox->GetOwner();
        auto* prop = propOwner ? world.ResolveEntityHandle(propOwner->GetEntityHandle()) : nullptr;
        // AddPart は持ち主への束縛を表す bOwnerBinding の部位にも、取得できるなら持ち主のハンドルを入れる。
        const auto targetHandle = part->Binding.IsValid() ? part->Binding
            : (hurtOwner ? hurtOwner->GetEntityHandle() : Core::EntityHandle{});
        const auto* target = world.ResolveEntityHandle(targetHandle);
        if (!prop || !target || prop == target || prop->IsPendingDestroy() || target->IsPendingDestroy())
        {
            return;
        }
        auto* attach = prop->GetComponent<SurfaceAttachComponent>();
        const auto* mesh = target->GetComponent<Core::Component::SkinnedMeshComponent>();
        if (!mesh || (attach && attach->IsAttached()))
        {
            return;
        }

        const SurfaceStabRejectedEvent rejection{prop->GetObjectId(), target->GetObjectId(), event.Point, event.Normal};
        Core::Animation::SurfaceAnchorPoseView pose;
        const Core::SkinnedMeshResource* resource = nullptr;
        if (!SurfaceAttachComponent::TryMakePoseView(*mesh, *target, pose, resource) || pose.Palette.size() > UINT32_MAX)
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }

        const auto jointCount = static_cast<uint32_t>(pose.Palette.size());
        Core::Container::FixedArray<uint32_t, Combat::kMaxHurtboxAnchorJoints> namedJoints;
        Core::Container::Span<const uint32_t> joints;
        if (part->AnchorJointCount == 0 && !part->JointName.IsValid())
        {
            if (m_AllJoints.size() != jointCount)
            {
                m_AllJoints.resize(jointCount);
                std::iota(m_AllJoints.begin(), m_AllJoints.end(), uint32_t{0});
            }
            joints = {m_AllJoints.data(), m_AllJoints.size()};
        }
        else
        {
            const auto nameCount = part->AnchorJointCount == 0 ? size_t{1}
                : std::min<size_t>(part->AnchorJointCount, part->AnchorJoints.size());
            size_t foundCount = 0;
            for (size_t index = 0; index < nameCount; ++index)
            {
                const auto name = part->AnchorJointCount == 0 ? part->JointName : part->AnchorJoints[index];
                const int32_t joint = mesh->FindJointIndex(name);
                if (joint >= 0 && static_cast<uint32_t>(joint) < jointCount)
                {
                    namedJoints[foundCount++] = static_cast<uint32_t>(joint);
                }
            }
            joints = {namedJoints.data(), foundCount};
        }
        if (joints.empty())
        {
            NotifyRejected(rejection, StabMissReason::NoCandidates);
            return;
        }

        const auto* buckets = FindOrBuildBuckets(*resource, jointCount);
        if (!buckets)
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }

        const Core::Animation::StabQuery query{MakeStabRay(snapshot->Volume, event), kRayMaxDistanceMeters,
                                               kRayMaxSnapDistanceMeters, joints};
        const auto result = Core::Animation::FindSurfacePoint(query, *buckets, *resource, pose);
        if (result.Kind == Core::Animation::StabResultKind::Miss)
        {
            NotifyRejected(rejection, result.Reason);
            return;
        }

        const auto fallbackJoint = FindFallbackJoint(*buckets, joints, result.TriangleIndex);
        if (fallbackJoint >= pose.JointModelMatrices.size())
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }
        const auto jointWorld = pose.JointModelMatrices[fallbackJoint] * pose.OwnerWorld;
        const float determinant = Math::MatrixUtils::Determinant(jointWorld);
        if (!std::isfinite(determinant) || determinant == 0.0f)
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }
        const auto offset = Math::MatrixUtils::TransformPointRowVector(Math::MatrixUtils::InverseScaleInvariant(jointWorld),
                                                                       result.WorldPosition);
        if (!std::isfinite(offset.x) || !std::isfinite(offset.y) || !std::isfinite(offset.z))
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }
        const SurfaceAttachParams params{
            targetHandle, {result.TriangleIndex, result.U, result.V, result.MeshRevision, fallbackJoint, offset},
            snapshot->StabDepthMeters, snapshot->StabInsertSeconds, snapshot->StabPullSeconds};

        if (!attach)
        {
            attach = world.CreateComponent<SurfaceAttachComponent>(prop);
        }
        if (!attach || !attach->AttachToSurface(params))
        {
            NotifyRejected(rejection, StabMissReason::InvalidInput);
            return;
        }

        // OnStuck の受け手が登録を解除したり別の攻撃を始めたりできるため、同じ攻撃の窓だけを閉じる。
        const auto* registered = runtime.FindHitbox(event.HitboxIndex);
        if (registered && !registered->IsPendingDestroy() && registered->GetAttackInstanceId() == event.AttackInstanceId)
        {
            // 登録簿は非 const のコンポーネントを保持し、検索口だけが const ポインタを返す。
            const_cast<Combat::HitboxComponent*>(registered)->EndAttack();
        }
    }
} // namespace NorvesLib::Modules::Gameplay::Grip
