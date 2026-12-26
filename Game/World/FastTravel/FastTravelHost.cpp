// ファストトラベルの要求をエンジンに渡し、移動とカメラの姿勢が決まったら到着を確定する。
#include "FastTravelHost.h"

#include "FastTravelPlayer.h"
#include "CameraLateUpdate.h"
#include "Component/CameraComponent.h"
#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
#include "Gameplay/Camera/FollowCameraComponent.h"
#include "Gameplay/World/ZoneSensorComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Physics/CharacterBodyComponent.h"
#include "Physics/RigidBodyComponent.h"

#include <cmath>

namespace Game::FastTravel
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    namespace Physics = NorvesLib::Modules::Physics;
    using Core::Engine::EPauseReason;
    using Math::Vector3;

    namespace
    {
        constexpr float kArrivalTolerance = 0.01f; // 1 cm
        constexpr float kHeadingToleranceRadians = 0.5f * (Math::Constants::PI / 180.0f);

        bool IsAtTarget(const Vector3& position, const Vector3& target)
        {
            return (position - target).LengthSquared() <= kArrivalTolerance * kArrivalTolerance;
        }

        float HeadingRadians(float degrees)
        {
            return std::remainder(degrees, 360.0f) * (Math::Constants::PI / 180.0f);
        }

        float HeadingDeltaRadians(const Core::Entity& root, float yawDegrees)
        {
            const auto forward = root.GetRotation() * Vector3::UnitZ;
            const float yaw = std::atan2(forward.x, forward.z);
            return std::remainder(HeadingRadians(yawDegrees) - yaw, Math::Constants::TWO_PI);
        }

        void ClearMotion(Physics::CharacterBodyComponent& body)
        {
            // モードを切り替えると、次の物理ステップに残っている移動と回転が消える。
            using Mode = Physics::CharacterMovementMode;
            const auto mode = body.GetMovementMode();
            body.SetMovementMode(mode == Mode::Walking ? Mode::External : Mode::Walking);
            body.SetMovementMode(mode);
        }

        void MarkSensorsTeleported(Core::Entity& entity)
        {
            using NorvesLib::Modules::Gameplay::World::ZoneSensorComponent;
            for (auto* inner : entity.GetInners())
            {
                auto* sensor = Core::CastTo<ZoneSensorComponent>(inner);
                if (sensor && !sensor->IsPendingDestroy())
                {
                    sensor->MarkTeleported();
                }
            }
            for (auto* child : entity.GetChildEntities())
            {
                if (!child->IsPendingDestroy())
                {
                    MarkSensorsTeleported(*child);
                }
            }
        }
    } // namespace

    FastTravelHost::~FastTravelHost()
    {
        Detach();
    }

    void FastTravelHost::Attach(Core::Engine::Engine& engine)
    {
        if (m_Engine != &engine)
        {
            Detach();
            m_Engine = &engine;
        }
    }

    void FastTravelHost::Detach()
    {
        if (!m_Engine)
        {
            return;
        }
        ResolveTeleport();
        m_Teleport = {};
        CancelSnapLoad();
        m_Snap = {};
        ClearPrefetch();
        SetFadeAlpha(0.0f);

        // ポーズ解除の通知中に新しい要求を受け付けないよう、先に接続を外す。
        auto& pause = m_Engine->GetSimulationPauseState();
        m_Engine = nullptr;
        for (size_t i = 0; i < static_cast<size_t>(EPauseReason::Count); ++i)
        {
            while (m_PauseCounts[i] != 0)
            {
                --m_PauseCounts[i];
                pause.Pop(static_cast<EPauseReason>(i));
            }
        }
    }

    void FastTravelHost::SetFadeAlpha(float alpha)
    {
        if (!m_Engine || (alpha == 0.0f && m_FadeAlpha == 0.0f))
        {
            return;
        }
        Core::UI::UiFadeRequest fade;
        fade.FromAlpha = alpha;
        fade.ToAlpha = alpha;
        fade.DurationSeconds = 0.0f;
        fade.ColorLinear = {0.0f, 0.0f, 0.0f, 1.0f};
        m_Engine->GetUiSystem().GetFade().Start(fade);
        m_FadeAlpha = alpha;
    }

    void FastTravelHost::PushPause(EPauseReason reason)
    {
        if (!m_Engine || reason >= EPauseReason::Count)
        {
            return;
        }
        // Push の変更通知から Detach が呼ばれても、今回の分まで外せるようにする。
        auto& count = m_PauseCounts[static_cast<size_t>(reason)];
        ++count;
        if (!m_Engine->GetSimulationPauseState().Push(reason))
        {
            --count;
        }
    }

    void FastTravelHost::PopPause(EPauseReason reason)
    {
        if (!m_Engine || reason >= EPauseReason::Count)
        {
            return;
        }
        auto& count = m_PauseCounts[static_cast<size_t>(reason)];
        if (count != 0)
        {
            --count;
            m_Engine->GetSimulationPauseState().Pop(reason);
        }
    }

    void FastTravelHost::Prefetch(const Vector3& position)
    {
        if (m_Engine && m_Engine->GetStreamingSystem().PrefetchHint(position))
        {
            m_bHasPrefetch = true;
        }
    }

    void FastTravelHost::ClearPrefetch()
    {
        if (m_Engine && m_bHasPrefetch)
        {
            m_Engine->GetStreamingSystem().ClearPrefetchHint();
            m_bHasPrefetch = false;
        }
    }

    bool FastTravelHost::RequestSnapLoad(const Vector3& position)
    {
        if (!m_Engine)
        {
            return false;
        }
        auto& streaming = m_Engine->GetStreamingSystem();
        const auto previous = m_Snap;
        const auto serial = previous.Serial + 1;
        if (!streaming.HasManifest())
        {
            m_Snap = {serial, EFastTravelSnapStatus::Ready, false};
            return true;
        }

        // 受理と同時に前の要求の取消通知が届くので、先に新しい要求を記録する。
        m_Snap = {serial, EFastTravelSnapStatus::Pending, true};
        const auto onReady = [this, serial](const Core::Streaming::StreamingSnapResult& result)
        {
            if (serial != m_Snap.Serial)
            {
                return;
            }
            const bool ready = result.Status == Core::Streaming::EStreamingSnapStatus::Ready;
            m_Snap.Status = ready ? EFastTravelSnapStatus::Ready : EFastTravelSnapStatus::Failed;
            m_Snap.bOwnsLoad = ready;
        };
        if (!streaming.RequestSnapLoad(position, streaming.GetSettings().Ring.ActiveRadius, onReady))
        {
            m_Snap = previous;
            return false;
        }
        return true;
    }

    void FastTravelHost::CancelSnapLoad()
    {
        if (!m_Engine)
        {
            return;
        }
        // 未完了なら同期で Cancelled が届き、状態が Failed になる。Ready の後は保持だけが外れる。
        const bool ownsLoad = m_Snap.bOwnsLoad;
        m_Snap = {m_Snap.Serial, EFastTravelSnapStatus::Pending, false};
        if (ownsLoad)
        {
            m_Engine->GetStreamingSystem().CancelSnapLoad();
        }
    }

    bool FastTravelHost::TeleportRequest::QueueMotion(Physics::CharacterBodyComponent& body)
    {
        const float delta = HeadingDeltaRadians(*body.GetOwner(), YawDegrees);

        // Teleport が保留中の回転を消すので、向きは位置の後に渡す。
        if (body.Teleport(Position) != Physics::EPhysicsResult::Success)
        {
            return false;
        }
        if (body.MoveDelta({}, delta) != Physics::EPhysicsResult::Success)
        {
            ClearMotion(body);
            return false;
        }
        BodyId = body.GetComponentId();
        MotionGeneration = body.GetMotionGeneration();
        StepSerial = body.GetState().StepSerial;
        return true;
    }

    bool FastTravelHost::RequestTeleport(const Vector3& position, float yawDegrees)
    {
        if (!m_Engine)
        {
            return false;
        }
        const auto player = FindFastTravelPlayer(m_Engine->GetWorld());
        if ((m_Teleport.RootId != 0 && !m_Teleport.bFinished) || !player.IsValid() ||
            !std::isfinite(yawDegrees) || !std::isfinite(position.x) ||
            !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            CancelSnapLoad();
            return false;
        }

        TeleportRequest request;
        auto& root = *player.Root;
        request.RootId = root.GetObjectId();
        request.CameraOwnerId = player.Arm->GetOwner()->GetObjectId();
        request.SpringArmId = player.Arm->GetComponentId();
        request.CameraId = player.Camera->GetComponentId();
        request.StartPosition = root.GetPosition();
        request.Position = position;
        request.YawDegrees = yawDegrees;
        if (auto* body = root.GetComponent<Physics::CharacterBodyComponent>())
        {
            if (!request.QueueMotion(*body))
            {
                CancelSnapLoad();
                return false;
            }
        }
        else
        {
            auto transform = root.GetWorldTransform();
            transform.position = position;
            transform.rotation = Math::Quaternion(Vector3::UnitY, HeadingRadians(yawDegrees));
            root.SetWorldTransform(transform);
            if (auto* rigid = root.GetComponent<Physics::RigidBodyComponent>())
            {
                rigid->SetLinearVelocity({});
            }
            root.ResetRenderInterpolation();
        }
        m_Teleport = request;
        return true;
    }

    void FastTravelHost::CancelPendingMotion(Core::Entity& root)
    {
        auto* body = root.GetComponent<Physics::CharacterBodyComponent>();
        if (body && body->GetComponentId() == m_Teleport.BodyId &&
            body->GetMotionGeneration() == m_Teleport.MotionGeneration &&
            body->GetState().StepSerial == m_Teleport.StepSerial)
        {
            ClearMotion(*body);
        }
    }

    bool FastTravelHost::TryFinishTeleport(float dt, bool bRetry)
    {
        auto& world = m_Engine->GetWorld();
        auto* root = world.FindEntityByObjectId(m_Teleport.RootId);
        if (!root || root->IsPendingDestroy())
        {
            return false;
        }
        if (m_Teleport.bFinished)
        {
            return true;
        }

        if (m_Teleport.BodyId != 0)
        {
            auto* body = root->GetComponent<Physics::CharacterBodyComponent>();
            if (!body || body->IsPendingDestroy())
            {
                return false;
            }
            const bool sameBody = body->GetComponentId() == m_Teleport.BodyId;
            const bool sameMotion = sameBody && body->GetMotionGeneration() == m_Teleport.MotionGeneration;
            const bool stepped = sameBody && body->GetState().StepSerial > m_Teleport.StepSerial;
            const bool applied = stepped && (sameMotion || IsAtTarget(root->GetPosition(), m_Teleport.Position));
            m_Teleport.bPositionApplied |= applied;

            // 同じ世代でも物理ステップの前に別の回転が加算されることがある。
            const bool arrived = applied &&
                std::abs(HeadingDeltaRadians(*root, m_Teleport.YawDegrees)) <= kHeadingToleranceRadians;
            if (!arrived)
            {
                if (bRetry && (stepped || !sameMotion))
                {
                    m_Teleport.QueueMotion(*body);
                }
                return false;
            }
        }

        // 描画順が変わっても、要求時の組が同じ対象を追っている限りはそのまま使う。
        CameraLateUpdateState saved;
        saved.OwnerId = m_Teleport.CameraOwnerId;
        saved.SpringArmId = m_Teleport.SpringArmId;
        saved.CameraId = m_Teleport.CameraId;
        Core::Entity* owner = nullptr;
        FastTravelPlayer player{root};
        if (!saved.Resolve(world, owner, player.Arm, player.Camera) ||
            FastTravelPlayer::ResolveRoot(*player.Arm) != root)
        {
            player = FindFastTravelPlayer(world, root);
        }
        if (player.IsValid())
        {
            auto* follow = Core::CastTo<Gameplay::FollowCameraComponent>(player.Arm);
            if (follow && !follow->CutToHeading(m_Teleport.YawDegrees, dt))
            {
                return false;
            }
            player.Camera->MarkCameraCut();
        }
        MarkSensorsTeleported(*root);
        m_Teleport.bFinished = true;
        return true;
    }

    void FastTravelHost::LateUpdate(float dt)
    {
        if (m_Engine && m_Teleport.RootId != 0 && !m_Teleport.bFinished)
        {
            TryFinishTeleport(dt, true);
        }
    }

    bool FastTravelHost::ResolveTeleport()
    {
        if (!m_Engine || m_Teleport.RootId == 0)
        {
            return false;
        }
        if (TryFinishTeleport(0.0f, false))
        {
            return true;
        }
        auto* root = m_Engine->GetWorld().FindEntityByObjectId(m_Teleport.RootId);
        if (root && !root->IsPendingDestroy())
        {
            if (m_Teleport.BodyId != 0)
            {
                CancelPendingMotion(*root);
            }
            // 物理ステップが失敗しても、先に位置だけが書き換わることがある。
            const auto position = root->GetPosition();
            if (m_Teleport.BodyId == 0 || m_Teleport.bPositionApplied ||
                (position != m_Teleport.StartPosition && IsAtTarget(position, m_Teleport.Position)))
            {
                MarkSensorsTeleported(*root);
            }
        }
        m_Teleport = {};
        CancelSnapLoad();
        return false;
    }

    uint64_t FastTravelHost::GetRenderedFrameCount() const
    {
        return m_Engine ? m_Engine->GetRenderWorld().GetRenderedFrameCount() : 0;
    }

    bool FastTravelHost::HasPendingAsyncAssets() const
    {
        return m_Engine && m_Engine->GetRenderWorld().HasPendingAsyncAssets();
    }

    void FastTravelHost::AdvanceTime(double minutes)
    {
        if (m_Engine && m_Engine->GetEnvironment().IsEnabled())
        {
            auto& environment = m_Engine->GetEnvironment();
            environment.SkipTo(environment.GetBaseState().GameTimeSeconds + minutes * 60.0);
        }
    }

    void FastTravelHost::RequestAutosave(const Container::String& reason)
    {
        if (m_Engine)
        {
            Core::GEngine.GetSaveService().RequestAutosave(reason);
        }
    }
} // namespace Game::FastTravel
