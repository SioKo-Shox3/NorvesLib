// 音の振幅を可聴半径に換算し、発生元のコライダーとともに AI へ渡す。
#include "NoiseSinkBridge.h"

#include "AI/Perception/PerceptionTypes.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "Engine/Engine.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"
#include "Scene/AcousticTransmission.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace AI = NorvesLib::Modules::AI;
    namespace Physics = NorvesLib::Modules::Physics;

    namespace
    {
        float ComputeHearingRadius(float referenceM, float radiusM, float amplitude)
        {
            if (!std::isfinite(amplitude) || amplitude <= 0.0f)
            {
                return 0.0f;
            }

            // 振幅 A の音を、聴覚の閾値 T が T(R′) = T(R) − 20 log10(A) となる半径 R′ に換算する。
            const float amplitudeDb = 20.0f * std::log10(amplitude);
            if (std::abs(amplitudeDb) < 1.0e-6f)
            {
                return radiusM;
            }

            const float targetDb = Core::Scene::ComputeHearingRadiusThresholdDb(referenceM, radiusM) - amplitudeDb;
            if (targetDb >= 0.0f)
            {
                // 基準距離以内では利得が一定なので、振幅に比例させて正の半径を保つ。
                return std::clamp(radiusM * amplitude, FLT_TRUE_MIN, referenceM);
            }

            float low = referenceM;
            float high = Core::Scene::kAcousticDistanceMaxM;
            if (Core::Scene::ComputeAcousticDistanceGainDb(referenceM, high) >= targetDb)
            {
                return high;
            }

            // 幾何平均で対数距離を二分し、利得が目標以上になる最も遠い点を下端に残す。
            for (int i = 0; i < 40; ++i)
            {
                const float mid = static_cast<float>(std::sqrt(static_cast<double>(low) * high));
                if (mid == low || mid == high)
                {
                    break;
                }
                if (Core::Scene::ComputeAcousticDistanceGainDb(referenceM, mid) >= targetDb)
                {
                    low = mid;
                }
                else
                {
                    high = mid;
                }
            }
            return low;
        }

        Core::Scene::ColliderHandle FindSourceCollider(const Core::Entity& entity, bool bIsSource)
        {
            if (entity.IsPendingDestroy() || (!bIsSource &&
                (entity.GetComponent<AI::PerceiverComponent>() || entity.GetComponent<AI::StimulusEmitterComponent>())))
            {
                return {};
            }

            const auto& inners = entity.GetInners();
            for (const auto* inner : inners)
            {
                const auto* collider = Core::CastTo<Physics::ColliderComponent>(inner);
                if (collider && !collider->IsPendingDestroy())
                {
                    const auto handle = collider->GetColliderHandle();
                    if (handle.IsValid())
                    {
                        return handle;
                    }
                }
            }

            // AI の CollectBody と同じく、別の知覚者や刺激源を除いて子を登録順の逆にたどる。
            for (auto it = inners.rbegin(); it != inners.rend(); ++it)
            {
                const auto* child = Core::CastTo<Core::Entity>(*it);
                if (!child)
                {
                    continue;
                }
                const auto handle = FindSourceCollider(*child, false);
                if (handle.IsValid())
                {
                    return handle;
                }
            }
            return {};
        }
    } // 無名名前空間

    NoiseSinkBridge::NoiseSinkBridge(const AudioModule::AudioNoiseQueue& queue, AI::INoiseSink& sink,
                                     const Core::Engine::Engine& engine, NoiseSinkBridgeSettings settings)
        : m_Queue(queue), m_Sink(sink), m_Engine(engine), m_Settings(settings), m_Cursor(queue.CreateCursor())
    {
    }

    void NoiseSinkBridge::Tick()
    {
        AudioModule::AudioNoiseEvent events[32];
        const Core::Container::Span<AudioModule::AudioNoiseEvent> batch(events);
        const auto& acoustics = m_Engine.GetAcoustics().GetSettings();
        uint32_t count;
        do
        {
            count = m_Queue.Read(m_Cursor, batch);
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto& event = events[i];
                const float referenceM = acoustics.GetClass(event.Category).ReferenceDistanceM;
                const float radiusM = ComputeHearingRadius(referenceM, event.RadiusMeters, event.Loudness);
                if (radiusM <= 0.0f)
                {
                    ++m_Diagnostics.DroppedCount;
                    continue;
                }

                AI::NoiseEvent noise;
                noise.Position = event.Position;
                noise.Loudness = radiusM;
                noise.Kind = event.Category;
                noise.Lifetime = m_Settings.LifetimeSeconds;
                if (event.SourceEntity.IsValid())
                {
                    if (const auto* source = m_Engine.GetWorld().ResolveEntityHandle(event.SourceEntity))
                    {
                        noise.SourceCollider = FindSourceCollider(*source, true);
                    }
                }

                if (m_Sink.Submit(noise))
                {
                    ++m_Diagnostics.SubmittedCount;
                }
                else
                {
                    ++m_Diagnostics.DroppedCount;
                }
            }
        } while (count == batch.size());
    }
} // 名前空間 Game::Gameplay::Audio
