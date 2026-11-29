// 固定ステップで刺激を収集し、知覚者の更新が完了した時点の記憶を公開する。
#include "AI/Perception/PerceptionService.h"

#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "AI/Perception/StimulusEvaluation.h"
#include "Component/GroundContactComponent.h"
#include "Physics/ColliderComponent.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        constexpr size_t kMaxActiveNoises = 1024;

        Core::Scene::ColliderHandle GetCollider(const Core::Entity& owner)
        {
            const auto* collider = owner.GetComponent<Physics::ColliderComponent>();
            return collider ? collider->GetColliderHandle() : Core::Scene::ColliderHandle{};
        }

        float GetSurfaceDb(const Core::Entity& owner, const Core::Scene::SurfaceRegistry& surfaces)
        {
            const auto* contact = owner.GetComponent<Core::Component::GroundContactComponent>();
            if (!contact || !contact->GetGroundContactState().Body.bHit)
            {
                return 0.0f;
            }
            const auto& sample = contact->GetGroundContactState().Body.Surface;
            return std::lerp(surfaces.GetDesc(sample.Primary).Audio.NoiseLevelDb,
                             surfaces.GetDesc(sample.Secondary).Audio.NoiseLevelDb, sample.SecondaryWeight);
        }

        bool InHearingRange(const NoiseEvent& event, const Math::Vector3& ear, float windFactorMax)
        {
            const double dx = static_cast<double>(event.Position.x) - ear.x;
            const double dz = static_cast<double>(event.Position.z) - ear.z;
            const double radius = static_cast<double>(event.Loudness) * windFactorMax;
            return dx * dx + dz * dz <= radius * radius;
        }

        bool StimulusLess(const auto& a, const auto& b)
        {
            return a.Target == b.Target ? a.Sense < b.Sense : IsPerceptionTargetLess(a.Target, b.Target);
        }

        template<typename T>
        T* ResolveComponent(const Core::Container::VariableArray<T*>& components, size_t index, const Core::World& world)
        {
            if (index >= components.size())
            {
                return nullptr;
            }
            auto* component = components[index];
            const auto* owner = component->GetOwner();
            return owner && owner->GetWorld() == &world && owner->template GetComponent<T>() == component ? component : nullptr;
        }
    }

    void PerceptionService::Initialize(Core::Engine::Engine& engine, const PerceptionTuning& tuning)
    {
        m_Engine = &engine;
        m_EngineGrass.SetVegetation(&engine.GetVegetation());
        m_EngineWind.SetEnvironment(&engine.GetEnvironment());
        m_Tuning = tuning;
        const auto required = GetMaxPerceptionPairCost(tuning.Vision);
        auto& service = m_Tuning.Service;
        if (service.RaysPerStep < required.Rays || service.GrassSamplesPerStep < required.GrassSamples)
        {
            service.RaysPerStep = std::max(service.RaysPerStep, required.Rays);
            service.GrassSamplesPerStep = std::max(service.GrassSamplesPerStep, required.GrassSamples);
            NORVES_LOG_WARNING("AI", "知覚の 1 組が固定ステップの予算に収まるよう調整しました。レイ %u → %u 本、草の標本 %u → %u 点。",
                tuning.Service.RaysPerStep, service.RaysPerStep, tuning.Service.GrassSamplesPerStep, service.GrassSamplesPerStep);
        }
        m_Scheduler.SetBudget({service.RaysPerStep, service.GrassSamplesPerStep});
        m_Scheduler.SetUpdateHzRange(tuning.Service.MinUpdateHz, tuning.Service.MaxUpdateHz);
    }

    void PerceptionService::Reset()
    {
        for (auto* perceiver : m_Perceivers)
        {
            perceiver->m_bRegistered = false;
        }
        for (auto* emitter : m_Emitters)
        {
            emitter->m_bRegistered = false;
        }
        m_Perceivers.clear();
        m_Emitters.clear();
        m_ActiveNoises.clear();
        m_Memories.clear();
        m_Scheduler.Clear();
        m_Grid.Clear();
        m_Sources.clear();
        m_PreviousSources.clear();
        m_MaxScentStrength = 0.0f;
        m_ColliderTargets.clear();
        m_Xs.clear();
        m_Zs.clear();
        m_Neighbors.clear();
        m_Items.clear();
        m_LineOfSight = {};
        m_SightRequests.clear();
        m_PendingSights.clear();
        m_SightResults.clear();
#if NORVES_ENABLE_DEBUG_OUTPUT
        m_DebugSightLines.clear();
#endif
        m_NextStimuli.clear();
        m_ElapsedSeconds = 0.0;
        m_NoiseSequence = 0;
        SetPlayerHintSink(nullptr);
        m_GrassSource = nullptr;
        m_WindSource = nullptr;
        m_EngineGrass.SetVegetation(nullptr);
        m_EngineWind.SetEnvironment(nullptr);
        m_Engine = nullptr;
    }

    void PerceptionService::RegisterPerceiver(PerceiverComponent& perceiver)
    {
        if (!perceiver.m_bRegistered && perceiver.GetOwner())
        {
            m_Perceivers.push_back(&perceiver);
            perceiver.m_bRegistered = true;
            const auto id = perceiver.GetOwnerId();
            auto [it, inserted] = m_Memories.try_emplace(id);
            if (inserted)
            {
                const auto* primary = perceiver.GetOwner()->GetComponent<PerceiverComponent>();
                it->second.UpdateHz = primary ? primary->UpdateHz.Get() : perceiver.UpdateHz.Get();
                m_Scheduler.AddPerceiver(id, it->second.UpdateHz);
            }
        }
    }

    void PerceptionService::UnregisterPerceiver(PerceiverComponent& perceiver)
    {
        const auto it = std::find(m_Perceivers.begin(), m_Perceivers.end(), &perceiver);
        if (it == m_Perceivers.end())
        {
            return;
        }
        m_Perceivers.erase(it);
        perceiver.m_bRegistered = false;

        const auto hasPerceiver = [this](uint64_t id)
        {
            return std::any_of(m_Perceivers.begin(), m_Perceivers.end(),
                [id](const PerceiverComponent* other) { return other->GetOwnerId() == id; });
        };
        if (const auto* owner = perceiver.GetOwner())
        {
            const auto id = owner->GetObjectId();
            if (!hasPerceiver(id))
            {
                m_Scheduler.RemovePerceiver(id);
                m_Memories.erase(id);
            }
        }
        else
        {
            // Entity から先に外された場合も、登録者がいなくなった記憶を取り除く。
            for (auto record = m_Memories.begin(); record != m_Memories.end();)
            {
                if (hasPerceiver(record->first))
                {
                    ++record;
                    continue;
                }
                m_Scheduler.RemovePerceiver(record->first);
                record = m_Memories.erase(record);
            }
        }
    }

    void PerceptionService::RegisterEmitter(StimulusEmitterComponent& emitter)
    {
        if (!emitter.m_bRegistered && emitter.GetOwner())
        {
            m_Emitters.push_back(&emitter);
            emitter.m_bRegistered = true;
        }
    }

    void PerceptionService::UnregisterEmitter(StimulusEmitterComponent& emitter)
    {
        const auto it = std::find(m_Emitters.begin(), m_Emitters.end(), &emitter);
        if (it != m_Emitters.end())
        {
            m_Emitters.erase(it);
            emitter.m_bRegistered = false;
        }
    }

    PerceiverComponent* PerceptionService::ResolvePerceiver(size_t index, const Core::World& world) const
    {
        return ResolveComponent(m_Perceivers, index, world);
    }

    StimulusEmitterComponent* PerceptionService::ResolveEmitter(size_t index, const Core::World& world) const
    {
        return ResolveComponent(m_Emitters, index, world);
    }

    bool PerceptionService::Submit(const NoiseEvent& event)
    {
        const auto& position = event.Position;
        if (!m_Engine || m_ActiveNoises.size() >= kMaxActiveNoises ||
            !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
            !std::isfinite(event.Loudness) || event.Loudness <= 0.0f ||
            !std::isfinite(event.Lifetime) || event.Lifetime <= 0.0f)
        {
            return false;
        }
        m_ActiveNoises.push_back({event, event.Lifetime, ++m_NoiseSequence});
        return true;
    }

    const PerceptionMemory* PerceptionService::FindMemory(uint64_t id) const
    {
        const auto it = m_Memories.find(id);
        return it != m_Memories.end() && it->second.Memory.UpdateCount > 0 ? &it->second.Memory : nullptr;
    }

    const IGrassFieldSource& PerceptionService::GetGrassFieldSource() const
    {
        return m_GrassSource ? *m_GrassSource : m_EngineGrass;
    }

    const IWindSource& PerceptionService::GetWindSource() const
    {
        return m_WindSource ? *m_WindSource : m_EngineWind;
    }

#if NORVES_ENABLE_DEBUG_OUTPUT
    void PerceptionService::GetDebugAudibleNoises(Core::Container::VariableArray<PerceptionDebugNoise>& out) const
    {
        out.clear();
        for (const auto& noise : m_ActiveNoises)
        {
            out.push_back({noise.Event.Position, noise.Event.Loudness, noise.RemainingSeconds});
        }
        for (const auto& source : m_Sources)
        {
            const auto& noise = source.MovementNoise;
            if (noise.RemainingSeconds > 0.0f)
            {
                out.push_back({noise.Event.Position, noise.Event.Loudness, noise.RemainingSeconds});
            }
        }
    }

    void PerceptionService::GetDebugPerceivers(Core::Container::VariableArray<PerceptionDebugPerceiver>& out) const
    {
        out.clear();
        for (const auto& [id, record] : m_Memories)
        {
            if (record.bResolved)
            {
                const auto& listener = record.Current;
                const auto vision = MakePerceiverVisionTuning(m_Tuning.Vision, listener.FieldOfViewDegrees);
                out.push_back({listener.Eye, listener.Forward, record.WindFilter.Filtered, vision.FieldOfViewDegrees});
            }
        }
    }
#endif

    void PerceptionService::GatherEmitters(const Core::World& world, float dt)
    {
        m_MaxScentStrength = 0.0f;
        m_PreviousSources.swap(m_Sources);
        m_Sources.clear();
        m_Xs.clear();
        m_Zs.clear();
        m_ColliderTargets.clear();
        for (size_t i = 0; i < m_Emitters.size(); ++i)
        {
            const auto* emitter = ResolveEmitter(i, world);
            if (!emitter)
            {
                continue;
            }
            const auto& owner = *emitter->GetOwner();
            m_Sources.push_back({{owner.GetObjectId(), GetCollider(owner)}, owner.GetWorldTransform().position,
                emitter->IsProne() ? emitter->PronePointHeights.Get() : emitter->StandingPointHeights.Get(),
                emitter->ScentStrength, emitter->MovementNoiseCoefficient, GetSurfaceDb(owner, m_Engine->GetSurfaceRegistry())});
        }
        std::sort(m_Sources.begin(), m_Sources.end(), [](const auto& a, const auto& b) { return IsPerceptionTargetLess(a.Target, b.Target); });
        auto previous = m_PreviousSources.begin();
        for (auto& source : m_Sources)
        {
            while (previous != m_PreviousSources.end() && previous->Target.ObjectId < source.Target.ObjectId)
            {
                ++previous;
            }
            if (previous != m_PreviousSources.end() && previous->Target.ObjectId == source.Target.ObjectId)
            {
                source.Speed = (source.Position - previous->Position).Length() / dt;
                source.MovementNoise = previous->MovementNoise;
            }
            const float radius = ComputeMovementLoudness(source.Speed, source.SurfaceDb, source.NoiseCoefficient, m_Tuning.Noise);
            if (radius > 0.0f)
            {
                const float lifetime = m_Tuning.Noise.MovementLifetimeSeconds;
                source.MovementNoise = {{source.Position, radius, Core::Scene::ESoundClass::Footstep, source.Target.Collider, lifetime},
                                        lifetime, ++m_NoiseSequence};
            }
            if (std::isfinite(source.ScentStrength) && source.ScentStrength > m_MaxScentStrength)
            {
                m_MaxScentStrength = source.ScentStrength;
            }
            m_Xs.push_back(source.Position.x);
            m_Zs.push_back(source.Position.z);
            if (source.Target.Collider.IsValid())
            {
                m_ColliderTargets.push_back(source.Target);
            }
        }
        m_Grid.Build(m_Xs, m_Zs);
        std::sort(m_ColliderTargets.begin(), m_ColliderTargets.end(), [](const auto& a, const auto& b)
        {
            return a.Collider == b.Collider ? a.ObjectId < b.ObjectId : a.Collider < b.Collider;
        });
    }

    void PerceptionService::GatherListeners(const Core::World& world, float dt)
    {
        for (auto& [id, record] : m_Memories)
        {
            record.bResolved = false;
            record.Memory.SinceUpdateSeconds += dt;
        }
        for (size_t i = 0; i < m_Perceivers.size(); ++i)
        {
            const auto* perceiver = ResolvePerceiver(i, world);
            if (!perceiver)
            {
                continue;
            }
            const auto& owner = *perceiver->GetOwner();
            const auto id = owner.GetObjectId();
            auto& record = m_Memories.at(id);
            const auto transform = owner.GetWorldTransform();
            record.Current = {{id, GetCollider(owner)}, transform.position, transform.rotation * Math::Vector3::UnitZ,
                transform.position + Math::Vector3{0.0f, perceiver->EyeHeight, 0.0f}, perceiver->VisionSensitivity,
                perceiver->HearingSensitivity, perceiver->SmellSensitivity, perceiver->FieldOfViewDegrees};
            record.bResolved = true;
            const float hz = perceiver->UpdateHz;
            if (hz != record.UpdateHz && !(std::isnan(hz) && std::isnan(record.UpdateHz)))
            {
                m_Scheduler.SetPerceiverUpdateHz(id, hz);
                record.UpdateHz = hz;
            }
        }
    }

    void PerceptionService::SetPlayerHintSink(PlayerHintSink* sink)
    {
        if (sink == m_HintSink)
        {
            return;
        }
        m_HintSink = sink;
        m_HintTracker.Reset();
        m_HintWindFilter.Reset();
        m_HintElapsedSeconds = 0.0f;
        m_HintCandidates.clear();
        m_HintTop.clear();
    }

    PerceptionTargetId PerceptionService::ResolveNoiseTarget(Core::Scene::ColliderHandle collider) const
    {
        const auto source = std::lower_bound(m_ColliderTargets.begin(), m_ColliderTargets.end(), collider,
            [](const auto& target, auto handle)
            {
                return target.Collider < handle;
            });
        return source != m_ColliderTargets.end() && source->Collider == collider ? *source : PerceptionTargetId{0, collider};
    }

    void PerceptionService::QueryNearbySources(const Math::Vector3& position, float smellSensitivity)
    {
        const float hearingRadius = m_Tuning.Noise.MaxLoudnessMeters * m_Tuning.Hearing.WindFactorMax;
        const float smellRadius = ComputeSmellSearchRadius(m_Tuning.Smell, m_Tuning.Stimulus, m_MaxScentStrength * smellSensitivity);
        m_Grid.QueryRadius(position.x, position.z, std::max({m_Tuning.Vision.MaxDistanceMeters, hearingRadius, smellRadius}), m_Neighbors);
    }

    uint32_t PerceptionService::BeginPerceiverUpdate(uint64_t id)
    {
        auto& record = m_Memories.at(id);
        record.Pairs.clear();
        record.Detected.clear();
        record.bUpdateResolved = record.bResolved;
        if (!record.bResolved)
        {
            return 0;
        }
        record.Listener = record.Current;
        const auto& listener = record.Listener;
        record.Vision = MakePerceiverVisionTuning(m_Tuning.Vision, listener.FieldOfViewDegrees);
        const auto addNoise = [&](const ActiveNoise& noise, PerceptionTargetId target)
        {
            const auto& event = noise.Event;
            if (target.ObjectId == id || (event.SourceCollider.IsValid() && event.SourceCollider == listener.Target.Collider))
            {
                return;
            }
            if (InHearingRange(event, listener.Eye, m_Tuning.Hearing.WindFactorMax))
            {
                record.Pairs.push_back({target, EPerceptionSense::Hearing, event.Position, event.Loudness,
                    EstimateHearingPairCost(event.Position, listener.Eye), event.Kind, noise.Sequence});
            }
        };
        for (const auto& noise : m_ActiveNoises)
        {
            addNoise(noise, ResolveNoiseTarget(noise.Event.SourceCollider));
        }
        QueryNearbySources(listener.Eye, listener.SmellSensitivity);
        const bool hasVision = std::isfinite(listener.VisionSensitivity) && listener.VisionSensitivity > 0.0f;
        for (const auto index : m_Neighbors)
        {
            const auto& source = m_Sources[index];
            if (source.Target.ObjectId == id)
            {
                continue;
            }
            if (hasVision)
            {
                Pair pair{source.Target, EPerceptionSense::Vision};
                const auto& heights = source.PointHeights;
                pair.TargetPoints[0] = source.Position + Math::Vector3{0.0f, heights.x, 0.0f};
                pair.TargetPoints[1] = source.Position + Math::Vector3{0.0f, heights.y, 0.0f};
                pair.TargetPoints[2] = source.Position + Math::Vector3{0.0f, heights.z, 0.0f};
                pair.Cost = EstimateVisionPairCost(listener.Eye, pair.TargetPoints, record.Vision);
                if (pair.Cost.GrassSamples > 0)
                {
                    record.Pairs.push_back(pair);
                }
            }
            if (source.MovementNoise.RemainingSeconds > 0.0f)
            {
                addNoise(source.MovementNoise, source.Target);
            }
            if (source.ScentStrength > 0.0f)
            {
                record.Pairs.push_back({source.Target, EPerceptionSense::Smell, source.Position, source.ScentStrength, GetSmellPairCost()});
            }
        }
        std::sort(record.Pairs.begin(), record.Pairs.end(), [](const Pair& a, const Pair& b)
        {
            return a.Target == b.Target && a.Sense == b.Sense ? a.NoiseSequence < b.NoiseSequence : StimulusLess(a, b);
        });
        return static_cast<uint32_t>(record.Pairs.size());
    }

    PerceptionWorkCost PerceptionService::GetPairCost(uint64_t id, uint32_t index) const
    {
        return m_Memories.at(id).Pairs[index].Cost;
    }

    void PerceptionService::EvaluatePair(MemoryRecord& record, const Pair& pair)
    {
        const auto& listener = record.Listener;
        PerceivedStimulus stimulus{pair.Target, pair.Sense, 0.0f, pair.Source, true};
        switch (pair.Sense)
        {
        case EPerceptionSense::Vision:
        {
            const size_t pairBegin = m_SightRequests.size();
            const auto& grass = GetGrassFieldSource();
            const auto& terrain = m_Engine->GetTerrainSystem();
            for (uint32_t pointIndex = 0; pointIndex < std::size(pair.TargetPoints); ++pointIndex)
            {
                const auto& point = pair.TargetPoints[pointIndex];
                const auto vision = EvaluateVisionPoint(listener.Eye, listener.Forward, point, &grass, &terrain, record.Vision);
                if (vision.Visibility > 0.0f)
                {
                    m_SightRequests.push_back({listener.Eye, point, {listener.Target.Collider, pair.Target.Collider}});
                    m_PendingSights.push_back({listener.Target.ObjectId, pair.Target, vision.Visibility, pointIndex, pairBegin});
                }
            }
            return;
        }
        case EPerceptionSense::Hearing:
        {
            const auto seed = MakeStimulusSeed(listener.Target.ObjectId, MakePerceptionSourceKey(pair.Target), pair.Sense);
            const HearingQuery query{pair.Source, listener.Eye, pair.Magnitude, pair.SoundClass, record.Wind, seed};
            const auto heard = EvaluateHearingStimulus(m_Engine->GetAcoustics(), query, listener.HearingSensitivity, m_Tuning.Hearing);
            stimulus.Strength = heard.Strength;
            stimulus.DirUncertainty = heard.DirUncertainty;
            break;
        }
        case EPerceptionSense::Smell:
        {
            const SmellQuery query{pair.Source, listener.Eye, pair.Magnitude, record.WindFilter.Filtered};
            stimulus.Strength = EvaluateSmellStimulus(query, listener.SmellSensitivity, m_Tuning.Smell, m_Tuning.Stimulus).Strength;
            break;
        }
        default: return;
        }
        if (stimulus.Strength > 0.0f)
        {
            record.Detected.push_back({stimulus, pair.NoiseSequence});
        }
    }

    void PerceptionService::ResolveSightLines()
    {
        m_LineOfSight.ExecuteBatch(m_Engine->GetSceneQuery(), m_SightRequests,
                                   {.ClearanceMeters = m_Tuning.Stimulus.SolidRayClearanceMeters}, m_SightResults);
        size_t i = 0;
        while (i < m_PendingSights.size())
        {
            const auto& first = m_PendingSights[i];
            auto& record = m_Memories.at(first.PerceiverId);
            size_t bestIndex = i;
            float bestStrength = 0.0f;
            do
            {
                const auto& sight = m_PendingSights[i];
                const auto result = m_SightResults[i];
                const float strength = ComputeVisionStrength(sight.Visibility, GetSolidTransmittance(result), record.Listener.VisionSensitivity);
                if (strength > bestStrength || (strength == bestStrength && sight.PointIndex < m_PendingSights[bestIndex].PointIndex))
                {
                    bestStrength = strength;
                    bestIndex = i;
                }
#if NORVES_ENABLE_DEBUG_OUTPUT
                const auto& request = m_SightRequests[i];
                m_DebugSightLines.push_back({request.From, request.To, sight.Visibility, result, strength});
#endif
                ++i;
            } while (i < m_PendingSights.size() && m_PendingSights[i].PairBegin == first.PairBegin);

            if (bestStrength > 0.0f)
            {
                record.Detected.push_back({{first.Target, EPerceptionSense::Vision, bestStrength, m_SightRequests[bestIndex].To, true}});
            }
        }
    }

    void PerceptionService::CompleteUpdate(MemoryRecord& record, float dt)
    {
        // 対象と感覚ごとに最も強い刺激を残す。同じ強さの騒音は発生順の早い方を採る。
        auto& detected = record.Detected;
        std::sort(detected.begin(), detected.end(), [](const DetectedStimulus& a, const DetectedStimulus& b)
        {
            if (a.Target != b.Target || a.Sense != b.Sense)
            {
                return StimulusLess(a, b);
            }
            return a.Strength != b.Strength ? a.Strength > b.Strength : a.NoiseSequence < b.NoiseSequence;
        });
        detected.erase(std::unique(detected.begin(), detected.end(), [](const DetectedStimulus& a, const DetectedStimulus& b)
        {
            return a.Target == b.Target && a.Sense == b.Sense;
        }), detected.end());
        auto& memory = record.Memory;
        m_NextStimuli.clear();
        auto old = memory.Stimuli.begin();
        auto fresh = record.Detected.begin();
        while (old != memory.Stimuli.end() || fresh != record.Detected.end())
        {
            if (fresh != record.Detected.end() && (old == memory.Stimuli.end() || !StimulusLess(*old, *fresh)))
            {
                if (old != memory.Stimuli.end() && !StimulusLess(*fresh, *old))
                {
                    ++old;
                }
                record.Awareness.try_emplace(fresh->Target);
                m_NextStimuli.push_back(*fresh++);
            }
            else
            {
                auto faded = *old++;
                faded.Strength = 0.0f;
                faded.SinceSeconds += dt;
                if (faded.SinceSeconds < m_Tuning.Awareness.MemorySeconds)
                {
                    m_NextStimuli.push_back(faded);
                }
            }
        }
        memory.Stimuli.swap(m_NextStimuli);
        memory.Targets.clear();
        auto stimulus = memory.Stimuli.begin();
        for (auto it = record.Awareness.begin(); it != record.Awareness.end();)
        {
            auto& [target, state] = *it;
            const bool hasStimulus = stimulus != memory.Stimuli.end() && stimulus->Target == target;
            AwarenessInput input;
            while (stimulus != memory.Stimuli.end() && stimulus->Target == target)
            {
                if (stimulus->Strength > input.Intensity)
                {
                    input = {stimulus->Strength, 1.0f, true, stimulus->LastKnownPos};
                }
                ++stimulus;
            }
            const auto seed = MakeStimulusSeed(record.Listener.Target.ObjectId, MakePerceptionSourceKey(target), EPerceptionSense::Vision);
            UpdateAwareness(state, input, m_Tuning.Awareness, dt, seed);
            if (!hasStimulus && state.Awareness == 0.0f && state.Level == EAwarenessLevel::Unaware && !state.bHasLastKnownPosition)
            {
                it = record.Awareness.erase(it);
                continue;
            }
            memory.Targets.push_back({target, state.Awareness, static_cast<EPerceptionAwareness>(state.Level),
                state.LastKnownPosition, state.bHasLastKnownPosition, state.SecondsSinceStimulus});
            ++it;
        }
        memory.SinceUpdateSeconds = 0.0f;
        ++memory.UpdateCount;
    }

    void PerceptionService::UpdatePlayerHints(float dt)
    {
        if (!m_HintSink)
        {
            return;
        }
        const auto* listener = m_HintSink->GetListener();
        if (!listener || !std::isfinite(listener->EarPosition.x) || !std::isfinite(listener->EarPosition.y) ||
            !std::isfinite(listener->EarPosition.z))
        {
            m_HintTracker.Reset();
            m_HintWindFilter.Reset();
            m_HintElapsedSeconds = 0.0f;
            m_HintSink->Publish({}, m_Tuning.Hint.BearingSectors);
            return;
        }
        m_HintElapsedSeconds += dt;
        if (m_HintElapsedSeconds < 1.0f / m_Tuning.Service.MaxUpdateHz)
        {
            return;
        }
        const float hintDt = m_HintElapsedSeconds;
        m_HintElapsedSeconds = 0.0f;
        m_HintCandidates.clear();
        const auto& ear = listener->EarPosition;
        const auto wind = GetWindSource().SampleWind(ear, m_ElapsedSeconds);
        const auto filteredWind = m_HintWindFilter.Update(wind, hintDt, m_Tuning.Smell.WindFilterSeconds);
        const auto isListener = [&](uint64_t objectId, Core::Scene::ColliderHandle collider)
        {
            return (listener->ObjectId != 0 && objectId == listener->ObjectId) ||
                   (collider.IsValid() && collider == listener->Collider);
        };
        const auto addNoise = [&](const NoiseEvent& event, const PerceptionTargetId& target)
        {
            if (isListener(target.ObjectId, event.SourceCollider) || !InHearingRange(event, ear, m_Tuning.Hearing.WindFactorMax))
            {
                return;
            }
            const auto sourceId = MakePerceptionSourceKey(target);
            const auto seed = MakeStimulusSeed(listener->ObjectId, sourceId, EPerceptionSense::Hearing);
            const HearingQuery query{event.Position, ear, event.Loudness, event.Kind, wind, seed};
            const auto heard = EvaluateHearingStimulus(m_Engine->GetAcoustics(), query, listener->HearingSensitivity, m_Tuning.Hearing);
            if (heard.Strength > 0.0f)
            {
                m_HintCandidates.push_back({EHintKind::Sound, sourceId, heard.PerceivedDirection, heard.Strength});
            }
        };
        for (const auto& noise : m_ActiveNoises)
        {
            addNoise(noise.Event, ResolveNoiseTarget(noise.Event.SourceCollider));
        }
        QueryNearbySources(ear, listener->SmellSensitivity);
        for (const auto index : m_Neighbors)
        {
            const auto& source = m_Sources[index];
            if (source.MovementNoise.RemainingSeconds > 0.0f)
            {
                addNoise(source.MovementNoise.Event, source.Target);
            }
            if (!(source.ScentStrength > 0.0f) || isListener(source.Target.ObjectId, source.Target.Collider))
            {
                continue;
            }
            const SmellQuery query{source.Position, ear, source.ScentStrength, filteredWind};
            const auto smell = EvaluateSmellStimulus(query, listener->SmellSensitivity, m_Tuning.Smell, m_Tuning.Stimulus);
            if (smell.Strength > 0.0f)
            {
                const double dx = static_cast<double>(source.Position.x) - ear.x;
                const double dz = static_cast<double>(source.Position.z) - ear.z;
                const double distance = std::hypot(dx, dz);
                if (distance > 0.0)
                {
                    const Math::Vector3 direction{static_cast<float>(dx / distance), 0.0f, static_cast<float>(dz / distance)};
                    m_HintCandidates.push_back({EHintKind::Scent, MakePerceptionSourceKey(source.Target), direction, smell.Strength});
                }
            }
        }
        m_HintTracker.Update(m_HintCandidates, hintDt, m_Tuning.Hint, m_HintTop);
        m_HintSink->Publish(m_HintTop, m_Tuning.Hint.BearingSectors);
    }

    void PerceptionService::Step(float dt)
    {
        if (!m_Engine || !std::isfinite(dt) || dt <= 0.0f)
        {
            return;
        }
        m_SightRequests.clear();
        m_PendingSights.clear();
#if NORVES_ENABLE_DEBUG_OUTPUT
        m_DebugSightLines.clear();
#endif
        m_ElapsedSeconds += dt;
        const auto& world = m_Engine->GetWorld();
        GatherEmitters(world, dt);
        GatherListeners(world, dt);
        m_Scheduler.Step(dt, *this, m_Items);
        for (const auto& item : m_Items)
        {
            auto& record = m_Memories.at(item.PerceiverId);
            if (!record.bResolved)
            {
                record.bUpdateResolved = false;
            }
            if (!record.bUpdateResolved)
            {
                continue;
            }
            record.Wind = GetWindSource().SampleWind(record.Listener.Eye, m_ElapsedSeconds);
            if (item.bBeginsUpdate)
            {
                record.WindFilter.Update(record.Wind, static_cast<float>(m_ElapsedSeconds - record.LastBeginSeconds), m_Tuning.Smell.WindFilterSeconds);
                record.LastBeginSeconds = m_ElapsedSeconds;
            }
            for (uint32_t i = item.PairBegin; i < item.PairEnd; ++i)
            {
                EvaluatePair(record, record.Pairs[i]);
            }
        }
        ResolveSightLines();
        for (const auto& item : m_Items)
        {
            if (item.bCompletesUpdate)
            {
                auto& record = m_Memories.at(item.PerceiverId);
                if (record.bUpdateResolved)
                {
                    CompleteUpdate(record, item.UpdateDeltaSeconds);
                }
            }
        }
        UpdatePlayerHints(dt);
        for (auto& source : m_Sources)
        {
            auto& noise = source.MovementNoise;
            if (noise.RemainingSeconds <= 0.0f)
            {
                continue;
            }
            noise.RemainingSeconds -= dt;
            if (noise.RemainingSeconds <= 0.0f)
            {
                noise = {};
            }
        }
        for (auto& noise : m_ActiveNoises)
        {
            noise.RemainingSeconds -= dt;
        }
        std::erase_if(m_ActiveNoises, [](const ActiveNoise& noise) { return noise.RemainingSeconds <= 0.0f; });
    }
}
