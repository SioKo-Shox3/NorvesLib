// ショットの被写体を光軸へ射影し、ディオプター空間でピントを送る。
#include "Cinematic/FocusController.h"

#include "Component/SkinnedMeshComponent.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Rendering/PathTracingCamera.h"
#include "Scene/SceneQuery.h"

#include <cmath>
#include <limits>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        float MinimumDistance(const Core::Rendering::CameraProxy& camera)
        {
            const auto& lens = camera.Cinematic.Lens;
            float focalLength = lens.FocalLengthMm / 1000.0f;
            if (lens.FocalLengthMm <= 0.0f && std::isfinite(lens.FocalLengthMm) &&
                std::isfinite(lens.SensorHeightMm))
            {
                focalLength = Core::Rendering::PathTracingCameraDetail::FocalLength(
                    camera.FieldOfView, Core::Rendering::CameraSensorHeightMeters(camera));
            }
            return focalLength * 1.01f;
        }
    }

    bool FocusController::ResolveDistance(const FocusSettings& settings, const FocusContext& context,
                                          const Core::Rendering::CameraProxy& camera,
                                          TargetIdentity& identity, float& distance)
    {
        identity.Mode = settings.Mode;
        if (settings.Mode == FocusMode::Manual)
        {
            identity.ManualDistance = settings.ManualDistance;
            distance = settings.ManualDistance;
            return std::isfinite(distance);
        }

        const Math::Vector3 position(camera.PositionX, camera.PositionY, camera.PositionZ);
        const double length = std::hypot(static_cast<double>(camera.ForwardX),
                                         static_cast<double>(camera.ForwardY),
                                         static_cast<double>(camera.ForwardZ));
        if (!std::isfinite(length) || length == 0.0 ||
            !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            return false;
        }
        const Math::Vector3 forward(static_cast<float>(camera.ForwardX / length),
                                    static_cast<float>(camera.ForwardY / length),
                                    static_cast<float>(camera.ForwardZ / length));

        Math::Vector3 point;
        switch (settings.Mode)
        {
        case FocusMode::TrackPoint:
            identity.Point = settings.TargetPoint;
            point = settings.TargetPoint;
            break;
        case FocusMode::TrackEntity:
        case FocusMode::TrackSocket:
        {
            const auto* entity = context.World ? context.World->FindEntityByObjectId(settings.TargetObjectId) : nullptr;
            if (!entity)
            {
                return false;
            }
            identity.World = context.World;
            identity.ObjectId = settings.TargetObjectId;
            identity.Point = settings.TargetOffset;
            if (settings.Mode == FocusMode::TrackEntity)
            {
                point = entity->GetWorldTransform().TransformPoint(settings.TargetOffset);
                break;
            }
            const auto* mesh = entity->GetComponent<Core::Component::SkinnedMeshComponent>();
            Math::Transform socket;
            if (!mesh || !mesh->GetSocketWorldTransform(settings.SocketName, socket))
            {
                return false;
            }
            identity.SocketHash = settings.SocketName.GetHash();
            point = socket.TransformPoint(settings.TargetOffset);
            break;
        }
        case FocusMode::Raycast:
        {
            const float limit = settings.RaycastMaxDistance;
            if (!context.SceneQuery || !std::isfinite(limit) || limit <= 0.0f)
            {
                return false;
            }
            const Math::Ray ray(position, forward);
            Core::Scene::PhysicsRaycastHit hit;
            const auto result = context.SceneQuery->Raycast(ray, limit, hit);
            if (result == Core::Scene::EPhysicsSceneQueryResult::Success)
            {
                if (hit.bHasEntity && hit.Entity.IsValid())
                {
                    identity.RayEntity = hit.Entity;
                }
                else
                {
                    identity.World = context.World;
                    identity.RayCollider = hit.Collider;
                }
                point = hit.Point;
                break;
            }
            if (result == Core::Scene::EPhysicsSceneQueryResult::WrongThread)
            {
                return false;
            }
            // 境界照会には上限がない。正規化した光軸上なのでレイの距離をそのまま使える。
            Core::Scene::RaycastHit boundsHit;
            if (!context.SceneQuery->Raycast(ray, boundsHit) ||
                !(boundsHit.Distance >= 0.0f && boundsHit.Distance <= limit))
            {
                return false;
            }
            if (boundsHit.HitEntity)
            {
                identity.RayEntity = boundsHit.HitEntity->GetEntityHandle();
                if (!identity.RayEntity.IsValid())
                {
                    identity.World = context.World;
                    identity.ObjectId = boundsHit.HitEntity->GetObjectId();
                }
            }
            distance = boundsHit.Distance;
            return true;
        }
        default:
            return false;
        }
        distance = Math::Vector3::Dot(point - position, forward);
        return std::isfinite(distance);
    }

    void FocusController::Reset()
    {
        *this = FocusController{};
    }

    float FocusController::GetCurrentDistance() const
    {
        return m_CurrentDiopters > 0.0 ? static_cast<float>(1.0 / m_CurrentDiopters) : 0.0f;
    }

    float FocusController::Update(const FocusSettings& settings, const FocusContext& context,
                                  const Core::Rendering::CameraProxy& camera, float unscaledDeltaSeconds)
    {
        if (settings.Mode == FocusMode::Manual &&
            std::isfinite(settings.ManualDistance) && settings.ManualDistance <= 0.0f)
        {
            Reset();
            return 0.0f;
        }

        const float minimum = MinimumDistance(camera);
        const bool bValidLens = std::isfinite(minimum) && minimum > 0.0f;
        if (!std::isfinite(unscaledDeltaSeconds) || unscaledDeltaSeconds <= 0.0f ||
            !std::isfinite(settings.SmoothTimeSeconds) || !std::isfinite(settings.RackDurationSeconds))
        {
            if (bValidLens)
            {
                if (unscaledDeltaSeconds == 0.0f && m_CurrentDiopters <= 0.0)
                {
                    TargetIdentity identity;
                    float distance = 0.0f;
                    if (ResolveDistance(settings, context, camera, identity, distance))
                    {
                        m_TargetDistance = std::fmax(distance, minimum);
                        m_PreviousTarget = identity;
                        const double target = 1.0 / m_TargetDistance;
                        if (std::isfinite(target) && target > 0.0)
                        {
                            m_CurrentDiopters = target;
                        }
                        m_Velocity = 0.0;
                        m_RackStartDiopters = 0.0;
                    }
                }
                const double maxDiopters = 1.0 / minimum;
                if (m_CurrentDiopters > maxDiopters)
                {
                    m_CurrentDiopters = maxDiopters;
                    m_Velocity = 0.0;
                }
                if (m_TargetDistance > 0.0f && m_TargetDistance < minimum)
                {
                    m_TargetDistance = minimum;
                }
            }
            return GetCurrentDistance();
        }

        TargetIdentity identity;
        float distance = 0.0f;
        if (bValidLens && ResolveDistance(settings, context, camera, identity, distance))
        {
            if (m_CurrentDiopters > 0.0 && settings.RackDurationSeconds > 0.0f &&
                identity != m_PreviousTarget)
            {
                m_RackStartDiopters = m_CurrentDiopters;
                m_RackElapsedSeconds = 0.0;
                m_Velocity = 0.0;
            }
            m_TargetDistance = std::fmax(distance, minimum);
            m_PreviousTarget = identity;
        }
        if (m_TargetDistance == 0.0f)
        {
            return 0.0f;
        }

        const double target = 1.0 / m_TargetDistance;
        double next = target;
        double velocity = 0.0;
        if (m_RackStartDiopters > 0.0 && settings.RackDurationSeconds > 0.0f)
        {
            m_RackElapsedSeconds += unscaledDeltaSeconds;
            if (m_RackElapsedSeconds < settings.RackDurationSeconds)
            {
                const float progress = static_cast<float>(m_RackElapsedSeconds / settings.RackDurationSeconds);
                next = std::lerp(m_RackStartDiopters, target, EvaluateBlendCurve(settings.RackCurve, progress));
            }
            else
            {
                m_RackStartDiopters = 0.0;
            }
        }
        else
        {
            m_RackStartDiopters = 0.0;
            if (m_CurrentDiopters > 0.0 && settings.SmoothTimeSeconds > 0.0f)
            {
                const double omega = 2.0 / settings.SmoothTimeSeconds;
                const double step = omega * unscaledDeltaSeconds;
                const double decay = std::exp(-step);
                const double offset = m_CurrentDiopters - target;
                const double slope = m_Velocity + omega * offset;
                // 臨界減衰の解析解。変位の符号が変わるステップでは目標に止める。
                const double candidate = std::lerp(target, m_CurrentDiopters, (1.0 + step) * decay)
                                       + m_Velocity * unscaledDeltaSeconds * decay;
                if (offset * (candidate - target) > 0.0)
                {
                    next = candidate;
                    velocity = (m_Velocity - slope * step) * decay;
                }
            }
        }

        // レンズが変わったフレームも、補間中のピント面を焦点距離の外側に保つ。
        if (bValidLens && next > 1.0 / minimum)
        {
            next = 1.0 / minimum;
            velocity = 0.0;
        }
        if (std::isfinite(next) && next >= 1.0 / (std::numeric_limits<float>::max)())
        {
            m_CurrentDiopters = next;
            m_Velocity = velocity;
        }
        else
        {
            m_Velocity = 0.0;
        }
        return GetCurrentDistance();
    }
} // namespace NorvesLib::Modules::Cinematic
