#include "Gameplay/Grip/SurfaceAttachComponent.h"

#include "Component/SkinnedMeshComponent.h"
#include "Component/SocketAttachmentComponent.h"
#include "Ecs/EcsRenderTypes.h"
#include "Ecs/EcsTypes.h"
#include "Gameplay/GameplayModule.h"
#include "Math/MatrixUtils.h"
#include "Math/QuaternionUtils.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Gameplay::Grip
{
    namespace
    {
        Core::Component::SkinnedMeshComponent* FindActiveMesh(const Core::Entity* target)
        {
            if (!target || target->IsPendingDestroy() || !target->IsActiveInHierarchy())
            {
                return nullptr;
            }
            auto* mesh = target->GetComponent<Core::Component::SkinnedMeshComponent>();
            return mesh && mesh->IsActive() && !mesh->IsPendingDestroy() ? mesh : nullptr;
        }

        const Core::SkinnedMeshResource* FindMeshResource(const Core::Component::SkinnedMeshComponent& mesh)
        {
            const auto& asset = mesh.GetSkeletalAsset();
            if (!asset || !asset->IsLoaded() || !asset->IsValid())
            {
                return nullptr;
            }
            const auto& resource = asset->GetMesh();
            return resource && resource->IsLoaded() && resource->IsValid() ? resource.get() : nullptr;
        }

        bool IsFinite(const Math::Vector3& v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsUniformScale(const Math::Vector3& scale)
        {
            if (!IsFinite(scale))
            {
                return false;
            }

            constexpr float kRelativeTolerance = 1e-4f;
            const double minScale = std::min(scale.x, std::min(scale.y, scale.z));
            const double maxScale = std::max(scale.x, std::max(scale.y, scale.z));
            const double maxMagnitude = std::max(std::abs(minScale), std::abs(maxScale));
            return maxMagnitude > 0.0 && maxScale - minScale <= kRelativeTolerance * maxMagnitude;
        }
    }

    IMPLEMENT_CLASS(SurfaceAttachComponent, Core::Component::Component)

    void SurfaceAttachComponent::Initialize()
    {
        Super::Initialize();
        SetTickGroup(Core::Component::ETickGroup::PostPhysics);
        SetTickGroupMask(Core::Component::TickGroupBit(Core::Component::ETickGroup::PostPhysics));
        SetTickPriority(kSurfaceAttachTickPriority);
    }

    void SurfaceAttachComponent::Finalize()
    {
        ClearAttachment(ESurfaceDetachReason::Manual, false);
        Super::Finalize();
    }

    void SurfaceAttachComponent::RegisterTick(Core::World& world)
    {
        Core::Component::ComponentTickRegistration registration;
        registration.Name = "SurfaceAttach.PostPhysics";
        registration.Groups = Core::Component::TickGroupBit(Core::Component::ETickGroup::PostPhysics);
        registration.TimeChannel = Core::Engine::TimeChannel::World;
        registration.Run = [](Core::Component::Component& component, float deltaTime)
        {
            static_cast<SurfaceAttachComponent&>(component).TickAttach(deltaTime);
        };
        registration.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsWorldTransform>().Type);
        registration.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsSkinnedRender>().Type);
        registration.Writes.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsLocalTransform>().Type);
        world.RegisterComponentTick(StaticClass(), registration);
    }

    Math::Matrix4x4 SurfaceAttachComponent::BuildFrameMatrix(const Core::Animation::SurfaceAnchorFrame& frame)
    {
        const auto& x = frame.Tangent;
        const auto& y = frame.Normal;
        const auto z = Math::Vector3::Cross(x, y);
        const auto& p = frame.Position;
        return Math::Matrix4x4(
            Math::Vector4(x.x, x.y, x.z, 0.0f),
            Math::Vector4(y.x, y.y, y.z, 0.0f),
            Math::Vector4(z.x, z.y, z.z, 0.0f),
            Math::Vector4(p.x, p.y, p.z, 1.0f));
    }

    bool SurfaceAttachComponent::TryInvertTransform(const Math::Matrix4x4& matrix, Math::Matrix4x4& outInverse)
    {
        const auto inverse = Math::MatrixUtils::InverseScaleInvariant(matrix);
        for (int row = 0; row < 4; ++row)
        {
            for (int column = 0; column < 4; ++column)
            {
                if (!std::isfinite(matrix.m[row][column]) || !std::isfinite(inverse.m[row][column]))
                {
                    return false;
                }
            }
        }

        // 浮動小数点の積の丸め誤差を許容しつつ、特異時に返る単位行列を検出する。
        constexpr float kIdentityTolerance = 1e-3f;
        const auto product = matrix * inverse;
        // 平行移動の行では大きな値同士が打ち消し合うため、左上の 3×3 だけを照合する。
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                const float expected = row == column ? 1.0f : 0.0f;
                if (!(std::abs(product.m[row][column] - expected) <= kIdentityTolerance))
                {
                    return false;
                }
            }
        }

        outInverse = inverse;
        return true;
    }

    bool SurfaceAttachComponent::TryMakePoseView(const Core::Component::SkinnedMeshComponent& mesh,
                                                  const Core::Entity& owner,
                                                  Core::Animation::SurfaceAnchorPoseView& outPose,
                                                  const Core::SkinnedMeshResource*& outMesh)
    {
        const auto* resource = FindMeshResource(mesh);
        Core::Animation::SurfaceAnchorPoseView pose;
        if (!resource || !mesh.TryGetBonePalette(pose.Palette))
        {
            return false;
        }

        const auto& joints = mesh.GetPoseSnapshot().JointModelMatrices;
        pose.JointModelMatrices = {joints.data(), joints.size()};
        const auto ownerWorld = owner.GetWorldTransform();
        pose.OwnerWorld = Math::MatrixUtils::CreateWorldRowVector(ownerWorld.position, ownerWorld.rotation,
                                                                ownerWorld.scale);
        outPose = pose;
        outMesh = resource;
        return true;
    }

    bool SurfaceAttachComponent::AttachToSurface(const SurfaceAttachParams& params)
    {
        if (IsAttached() || m_bSocketHandoffInProgress || !IsActive() || IsPendingDestroy() ||
            !std::isfinite(params.DepthMeters) || !std::isfinite(params.InsertSeconds) ||
            !std::isfinite(params.PullSeconds))
        {
            return false;
        }

        auto* owner = GetOwner();
        auto* world = owner ? owner->GetWorld() : nullptr;
        auto* module = world ? GameplayModule::FindBoundModule(*world) : nullptr;
        if (!module || !module->IsOwnerThread() || owner->IsPendingDestroy())
        {
            return false;
        }

        const auto* target = world->ResolveEntityHandle(params.Target);
        const auto* mesh = FindActiveMesh(target);
        Core::Animation::SurfaceAnchorPoseView pose;
        const Core::SkinnedMeshResource* resource = nullptr;
        if (!mesh || !TryMakePoseView(*mesh, *target, pose, resource))
        {
            return false;
        }

        const auto frame = Core::Animation::EvaluateSurfaceAnchor(params.Desc, *resource, pose);
        if (!frame.bValid)
        {
            return false;
        }

        Math::Matrix4x4 inverseOwnerWorld;
        if (!TryInvertTransform(pose.OwnerWorld, inverseOwnerWorld))
        {
            return false;
        }
        const auto anchorLocalPosition = Math::MatrixUtils::TransformPointRowVector(inverseOwnerWorld, frame.Position);
        if (!IsFinite(anchorLocalPosition))
        {
            return false;
        }

        const auto frameMatrix = BuildFrameMatrix(frame);
        Math::Matrix4x4 inverseFrame;
        if (!TryInvertTransform(frameMatrix, inverseFrame))
        {
            return false;
        }
        const auto propWorld = owner->GetWorldTransform();
        if (!IsUniformScale(propWorld.scale))
        {
            return false;
        }
        const auto propMatrix = Math::MatrixUtils::CreateWorldRowVector(propWorld.position, propWorld.rotation,
                                                                       propWorld.scale);
        // 行ベクトルでは物 → アンカー → ワールドの順に右から掛ける。
        const auto offset = propMatrix * inverseFrame;
        const auto initialPosition = (offset * frameMatrix).GetTranslationRow();
        auto& runtime = module->GetSurfaceAnchorRuntime();
        const auto meshComponentId = mesh->GetComponentId();
        if (!IsFinite(initialPosition) || !runtime.AcquireLodLock(*world, params.Target, meshComponentId))
        {
            return false;
        }

        m_Params = params;
        m_Params.DepthMeters = std::max(0.0f, params.DepthMeters);
        m_Params.InsertSeconds = std::max(0.0f, params.InsertSeconds);
        m_Params.PullSeconds = std::max(0.0f, params.PullSeconds);
        m_Frame = frame;
        m_AnchorLocalPosition = anchorLocalPosition;
        m_Motion.Reset();
        m_MotionSample = m_Motion.Update(frame, 0.0f, {}, true);
        m_AttachOffset = offset;
        // 一様スケールは回転と可換なので、剛体の基底で回転を追い、
        // 取り付け時のスケールを保つと offset × frame(t) の回転と拡縮を再現できる。
        m_RotationOffset = Math::MatrixUtils::CreateWorldRowVector(Math::Vector3::Zero, propWorld.rotation,
                                                                  Math::Vector3::One) * inverseFrame;
        m_RotationOffset.SetTranslationRow(Math::Vector3::Zero);
        m_PropScale = propWorld.scale;
        m_LodLockWorld = world;
        m_PropEntityId = owner->GetObjectId();
        m_TargetEntityId = target->GetObjectId();
        m_MeshComponentId = meshComponentId;
        m_SkeletalAsset = mesh->GetSkeletalAsset();
        m_LodLockEpoch = runtime.GetEpoch();

        owner->SetWorldTransform({initialPosition, propWorld.rotation, m_PropScale});
        auto* socket = owner->GetComponent<Core::Component::SocketAttachmentComponent>();
        if (socket && socket->GetAttachState() != Core::Component::AttachState::Detached)
        {
            // 同期通知で表面から外されても、ソケット解除が戻るまで再取り付けを受け付けない。
            m_bSocketHandoffInProgress = true;
            socket->Detach();
            m_bSocketHandoffInProgress = false;

            const auto* currentSocket = owner->GetComponent<Core::Component::SocketAttachmentComponent>();
            if (!IsAttached() || owner->IsPendingDestroy() ||
                (currentSocket && currentSocket->GetAttachState() != Core::Component::AttachState::Detached))
            {
                ClearAttachment(ESurfaceDetachReason::Manual, false);
                return false;
            }
        }

        owner->ResetRenderInterpolation();
        runtime.NotifyStuck({m_PropEntityId, m_TargetEntityId, frame.Position, frame.Normal});
        return true;
    }

    void SurfaceAttachComponent::Pull()
    {
        if (!IsAttached() || IsPulling())
        {
            return;
        }
        m_bPulling = true;
        m_PullStartDepth = m_CurrentDepth;
        m_ElapsedSeconds = 0.0f;
    }

    void SurfaceAttachComponent::Detach(ESurfaceDetachReason reason)
    {
        ClearAttachment(reason, true);
    }

    void SurfaceAttachComponent::ClearAttachment(ESurfaceDetachReason reason, bool bNotify)
    {
        if (!IsAttached())
        {
            return;
        }

        auto* world = m_LodLockWorld;
        const SurfaceAnchorEvent event{m_PropEntityId, m_TargetEntityId, m_Frame.Position, m_Frame.Normal, reason};
        const auto target = m_Params.Target;
        const auto meshComponentId = m_MeshComponentId;
        const auto epoch = m_LodLockEpoch;

        m_Params = {};
        m_Frame = {};
        m_AnchorLocalPosition = Math::Vector3::Zero;
        m_Motion.Reset();
        m_MotionSample = {};
        m_AttachOffset = Math::Matrix4x4::Identity;
        m_RotationOffset = Math::Matrix4x4::Identity;
        m_PropScale = Math::Vector3::One;
        m_LodLockWorld = nullptr;
        m_PropEntityId = 0;
        m_TargetEntityId = 0;
        m_MeshComponentId = 0;
        m_SkeletalAsset.reset();
        m_LodLockEpoch = 0;
        m_CurrentDepth = 0.0f;
        m_ElapsedSeconds = 0.0f;
        m_PullStartDepth = 0.0f;
        m_bPulling = false;

        // World の生存はモジュールとの結び付きで確認してから参照する。
        if (auto* module = GameplayModule::FindBoundModule(world))
        {
            auto& runtime = module->GetSurfaceAnchorRuntime();
            if (runtime.GetEpoch() == epoch)
            {
                runtime.ReleaseLodLock(*world, target, meshComponentId);
            }
            if (bNotify)
            {
                runtime.NotifyPulled(event);
            }
        }
    }

    void SurfaceAttachComponent::TickAttach(float worldDeltaSeconds)
    {
        if (!IsAttached())
        {
            return;
        }

        auto* owner = GetOwner();
        auto* world = owner ? owner->GetWorld() : nullptr;
        const auto* target = world ? world->ResolveEntityHandle(m_Params.Target) : nullptr;
        const auto* mesh = FindActiveMesh(target);
        if (!mesh)
        {
            Detach(ESurfaceDetachReason::TargetDestroyed);
            return;
        }
        if (mesh->GetComponentId() != m_MeshComponentId)
        {
            Detach(ESurfaceDetachReason::MeshChanged);
            return;
        }
        if (const auto attachedAsset = m_SkeletalAsset.lock();
            !attachedAsset || attachedAsset != mesh->GetSkeletalAsset())
        {
            Detach(ESurfaceDetachReason::MeshChanged);
            return;
        }
        const auto* resource = FindMeshResource(*mesh);
        if (!resource || resource->GetPoseRevision() != m_Params.Desc.MeshRevision)
        {
            Detach(ESurfaceDetachReason::MeshChanged);
            return;
        }

        // 再初期化で戻された固定は、存続中のアンカーが新しい世代で取り直す。
        if (auto* module = GameplayModule::FindBoundModule(*world))
        {
            auto& runtime = module->GetSurfaceAnchorRuntime();
            if (runtime.GetEpoch() != m_LodLockEpoch)
            {
                if (!runtime.AcquireLodLock(*world, m_Params.Target, m_MeshComponentId))
                {
                    Detach(ESurfaceDetachReason::TargetDestroyed);
                    return;
                }
                m_LodLockEpoch = runtime.GetEpoch();
            }
        }

        Core::Animation::SurfaceAnchorPoseView pose;
        if (!TryMakePoseView(*mesh, *target, pose, resource))
        {
            Detach(ESurfaceDetachReason::InvalidFrame);
            return;
        }
        const auto frame = Core::Animation::EvaluateSurfaceAnchor(m_Params.Desc, *resource, pose);
        if (!frame.bValid)
        {
            Detach(ESurfaceDetachReason::InvalidFrame);
            return;
        }

        Math::Matrix4x4 inverseOwnerWorld;
        if (!TryInvertTransform(pose.OwnerWorld, inverseOwnerWorld))
        {
            Detach(ESurfaceDetachReason::InvalidFrame);
            return;
        }
        const auto anchorLocalPosition = Math::MatrixUtils::TransformPointRowVector(inverseOwnerWorld, frame.Position);
        if (!IsFinite(anchorLocalPosition))
        {
            Detach(ESurfaceDetachReason::InvalidFrame);
            return;
        }

        m_Frame = frame;
        m_AnchorLocalPosition = anchorLocalPosition;
        m_MotionSample = m_Motion.Update(frame, worldDeltaSeconds);

        const float duration = IsPulling() ? m_Params.PullSeconds : m_Params.InsertSeconds;
        const float delta = std::isfinite(worldDeltaSeconds) ? std::max(0.0f, worldDeltaSeconds) : 0.0f;
        m_ElapsedSeconds = std::min(duration, m_ElapsedSeconds + delta);
        const float progress = duration > 0.0f ? m_ElapsedSeconds / duration : 1.0f;
        m_CurrentDepth = IsPulling() ? m_PullStartDepth * (1.0f - progress)
                                     : m_Params.DepthMeters * (progress * progress * (3.0f - 2.0f * progress));

        const auto frameMatrix = BuildFrameMatrix(frame);
        const auto worldMatrix = m_AttachOffset * frameMatrix;
        const auto position = worldMatrix.GetTranslationRow() - frame.Normal * m_CurrentDepth;
        if (!IsFinite(position))
        {
            Detach(ESurfaceDetachReason::InvalidFrame);
            return;
        }
        const auto rotationMatrix = m_RotationOffset * frameMatrix;
        // 行ベクトル用の行列の左上 3×3 は回転行列の転置なので、四元数の共役を取って Entity の回転に戻す。
        const auto rotation = Math::QuaternionUtils::Normalize(
            Math::QuaternionUtils::Conjugate(Math::QuaternionUtils::FromRotationMatrix(rotationMatrix)));
        owner->SetWorldTransform({position, rotation, m_PropScale});

        if (IsPulling() && progress >= 1.0f)
        {
            Detach(ESurfaceDetachReason::Pulled);
        }
    }
} // namespace NorvesLib::Modules::Gameplay::Grip
