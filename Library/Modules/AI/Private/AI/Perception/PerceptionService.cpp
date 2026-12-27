// 固定ステップで刺激を収集し、知覚者の更新が完了した時点の記憶を公開する。
#include "AI/Perception/PerceptionService.h"

#include "AI/Archetype/SteeringArchetype.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "AI/Perception/StimulusEvaluation.h"
#include "Component/GroundContactComponent.h"
#include "Physics/ColliderComponent.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        constexpr size_t kMaxActiveNoises = 1024;
        constexpr auto kMovementSoundClass = Core::Scene::ESoundClass::Footstep;
        constexpr uint64_t kPlayerHintWorkId = 0; // World が所有 Entity に振る番号は 1 から。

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
        m_Scheduler.SetUpdateHzRange(service.MinUpdateHz, service.MaxUpdateHz);
        m_Scheduler.AddPerceiver(kPlayerHintWorkId, service.MaxUpdateHz);
        // Reset で登録済みの場合も、今回読み込んだ周期を使う。
        m_Scheduler.SetPerceiverUpdateHz(kPlayerHintWorkId, service.MaxUpdateHz);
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
        m_bProcessingWork = false;
        m_bPendingMemoryCleanup = false;
        m_Scheduler.AddPerceiver(kPlayerHintWorkId, m_Tuning.Service.MaxUpdateHz);
        m_HintPairs.clear();
        m_HintLastBeginSeconds = 0.0;
        m_Grid.Clear();
        m_Sources.clear();
        m_PreviousSources.clear();
        m_MaxScentStrength = 0.0f;
        m_BodyColliders.clear();
        m_PendingEntities.clear();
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
        m_ObservedHintSink = nullptr;
        m_ObservedHintListenerGeneration = 0;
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

        // 風や草の照会中に解除された場合も、配った仕事と視線の処理が終わるまで記憶を保つ。
        if (m_bProcessingWork)
        {
            m_bPendingMemoryCleanup = true;
            return;
        }
        if (const auto* owner = perceiver.GetOwner())
        {
            const auto id = owner->GetObjectId();
            if (id != kPlayerHintWorkId && m_Memories.contains(id) && !HasPerceiver(id))
            {
                m_Scheduler.RemovePerceiver(id);
                m_Memories.erase(id);
            }
        }
        else
        {
            // Entity から先に外された場合も、登録者がいなくなった記憶を取り除く。
            RemoveUnregisteredMemories(false);
        }
    }

    bool PerceptionService::HasPerceiver(uint64_t id) const
    {
        return std::any_of(m_Perceivers.begin(), m_Perceivers.end(),
            [id](const PerceiverComponent* perceiver) { return perceiver->GetOwnerId() == id; });
    }

    void PerceptionService::RemoveUnregisteredMemories(bool bOnlyUnresolved)
    {
        for (auto record = m_Memories.begin(); record != m_Memories.end();)
        {
            // 別のワールドにいる知覚者も、所有 Entity の番号が同じ間は記憶を残す。
            if ((bOnlyUnresolved && record->second.bResolved) || HasPerceiver(record->first))
            {
                ++record;
                continue;
            }
            m_Scheduler.RemovePerceiver(record->first);
            record = m_Memories.erase(record);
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

    Core::Container::Span<const Core::Scene::ColliderHandle> PerceptionService::GetBodyColliders(const BodySnapshot& body) const
    {
        const Core::Container::Span<const Core::Scene::ColliderHandle> colliders = m_BodyColliders;
        return colliders.subspan(body.ColliderBegin, body.ColliderCount);
    }

    PerceptionService::BodySnapshot PerceptionService::CollectBody(const Core::Entity& owner)
    {
        BodySnapshot body{{owner.GetObjectId(), {}}, m_BodyColliders.size()};
        m_PendingEntities.push_back(&owner);
        while (!m_PendingEntities.empty())
        {
            const auto* entity = m_PendingEntities.back();
            m_PendingEntities.pop_back();
            if (entity->IsPendingDestroy() || (entity != &owner &&
                (entity->GetComponent<PerceiverComponent>() || entity->GetComponent<StimulusEmitterComponent>())))
            {
                continue;
            }

            // 親の分をすべて集めてから、子を積んだ順の逆にたどる。
            for (const auto* inner : entity->GetInners())
            {
                if (const auto* child = Core::CastTo<Core::Entity>(inner))
                {
                    m_PendingEntities.push_back(child);
                }
                else if (const auto* collider = Core::CastTo<Physics::ColliderComponent>(inner))
                {
                    const auto handle = collider->GetColliderHandle();
                    if (handle.IsValid() && !std::ranges::contains(GetBodyColliders(body), handle))
                    {
                        m_BodyColliders.push_back(handle);
                        ++body.ColliderCount;
                    }
                }
            }
        }
        if (body.ColliderCount > 0)
        {
            body.Target.Collider = m_BodyColliders[body.ColliderBegin];
        }
        return body;
    }

    const PerceptionService::EmitterSnapshot* PerceptionService::FindSource(uint64_t objectId) const
    {
        const auto source = std::lower_bound(m_Sources.begin(), m_Sources.end(), objectId,
            [](const auto& entry, uint64_t id) { return entry.Target.ObjectId < id; });
        return source != m_Sources.end() && source->Target.ObjectId == objectId ? &*source : nullptr;
    }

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
            m_Sources.push_back({CollectBody(owner), owner.GetWorldTransform().position,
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
                source.MovementNoise = {{source.Position, radius, kMovementSoundClass, source.Target.Collider, lifetime},
                                        lifetime, ++m_NoiseSequence};
            }
            if (std::isfinite(source.ScentStrength) && source.ScentStrength > m_MaxScentStrength)
            {
                m_MaxScentStrength = source.ScentStrength;
            }
            m_Xs.push_back(source.Position.x);
            m_Zs.push_back(source.Position.z);
            for (const auto collider : GetBodyColliders(source))
            {
                m_ColliderTargets.push_back({collider, source.Target});
            }
        }
        m_Grid.Build(m_Xs, m_Zs);
        std::sort(m_ColliderTargets.begin(), m_ColliderTargets.end(), [](const auto& a, const auto& b)
        {
            return a.Collider == b.Collider ? a.Target.ObjectId < b.Target.ObjectId : a.Collider < b.Collider;
        });
    }

    void PerceptionService::GatherListeners(const Core::World& world, float dt)
    {
        for (auto& [id, record] : m_Memories)
        {
            record.bResolved = false;
            record.Memory.SinceUpdateSeconds += dt;
            record.Memory.SinceObservationSeconds += dt;
            record.PendingObservationSeconds += dt;
        }
        for (size_t i = 0; i < m_Perceivers.size(); ++i)
        {
            auto* perceiver = ResolvePerceiver(i, world);
            if (!perceiver)
            {
                continue;
            }
            const auto& owner = *perceiver->GetOwner();
            const auto id = owner.GetObjectId();
            if (id == kPlayerHintWorkId)
            {
                continue;
            }
            // ResolvePerceiver が返すのは所有 Entity の先頭の PerceiverComponent。
            const float hz = perceiver->UpdateHz;
            auto [it, inserted] = m_Memories.try_emplace(id);
            auto& record = it->second;
            if (inserted)
            {
                record.UpdateHz = hz;
                m_Scheduler.AddPerceiver(id, hz);
            }
            else if (hz != record.UpdateHz && !(std::isnan(hz) && std::isnan(record.UpdateHz)))
            {
                m_Scheduler.SetPerceiverUpdateHz(id, hz);
                record.UpdateHz = hz;
            }
            // 登録後にパスを指定できるよう、初回の収集時とパスの変更時だけ目の高さを設定する。
            const auto& path = perceiver->ArchetypePath.Get();
            if (inserted || record.LastArchetypePath != path)
            {
                record.LastArchetypePath = path;
                if (const auto* archetype = m_Archetypes.Find(path); archetype && archetype->bHasEyeHeight)
                {
                    perceiver->EyeHeight = archetype->EyeHeight;
                }
            }

            const auto transform = owner.GetWorldTransform();
            const auto* source = FindSource(id);
            const BodySnapshot body = source ? static_cast<const BodySnapshot&>(*source) : CollectBody(owner);
            record.Current = {body, transform.position, transform.rotation * Math::Vector3::UnitZ,
                transform.position + Math::Vector3{0.0f, perceiver->EyeHeight, 0.0f}, perceiver->VisionSensitivity,
                perceiver->HearingSensitivity, perceiver->SmellSensitivity, perceiver->FieldOfViewDegrees};
            record.bResolved = true;
        }
        RemoveUnregisteredMemories(true);
    }

    void PerceptionService::SetPlayerHintSink(PlayerHintSink* sink)
    {
        if (sink == m_HintSink)
        {
            return;
        }
        // 次の歩までに元の貸し先に戻っても、途中で取り消した仕事を配り直す。
        m_ObservedHintSink = m_HintSink;
        m_HintSink = sink;
        CancelHintUpdate();
    }

    void PerceptionService::SyncHintListener()
    {
        const uint32_t generation = m_HintSink ? m_HintSink->GetListenerGeneration() : 0;
        if (m_HintSink == m_ObservedHintSink && generation == m_ObservedHintListenerGeneration)
        {
            return;
        }
        CancelHintUpdate();
        // 貸し先を替えたときも元に戻したときも、世代番号が同じでも今の貸し先に以前公開したヒントを消す。
        if (m_HintSink)
        {
            m_HintSink->Clear();
        }
        m_Scheduler.RestartPerceiverUpdate(kPlayerHintWorkId);
        m_ObservedHintSink = m_HintSink;
        m_ObservedHintListenerGeneration = generation;
    }

    void PerceptionService::CancelHintUpdate()
    {
        m_HintTracker.Reset();
        m_HintWindFilter.Reset();
        // 貸し先の差し替えから次の Step の照合までは配り役が古い添字を持つため、m_HintPairs は残す。
        m_HintState = EHintUpdateState::Cancelled;
        m_HintCandidates.clear();
        m_HintTop.clear();
    }

    void PerceptionService::CancelHintUpdateIfListenerChanged()
    {
        if (m_HintState == EHintUpdateState::Ready &&
            (!m_HintSink || m_HintSink->GetListenerGeneration() != m_HintListenerGeneration))
        {
            CancelHintUpdate();
            if (m_HintSink)
            {
                m_HintSink->Clear();
            }
        }
    }

    PerceptionTargetId PerceptionService::ResolveNoiseTarget(Core::Scene::ColliderHandle collider) const
    {
        const auto source = std::lower_bound(m_ColliderTargets.begin(), m_ColliderTargets.end(), collider,
            [](const auto& target, auto handle)
            {
                return target.Collider < handle;
            });
        return source != m_ColliderTargets.end() && source->Collider == collider ? source->Target : PerceptionTargetId{0, collider};
    }

    void PerceptionService::QueryNearbySources(const Math::Vector3& position, float smellSensitivity)
    {
        const double smellRadius = ComputeSmellSearchRadius(m_Tuning.Smell, m_Tuning.Stimulus,
            m_MaxScentStrength, smellSensitivity);
        const double visionRadius = m_Tuning.Vision.MaxDistanceMeters;
        const double radius = std::fmax(visionRadius, smellRadius);
        if (smellRadius >= kMaxStimulusSearchRadiusMeters || !std::isfinite(visionRadius) ||
            radius > std::numeric_limits<float>::max())
        {
            m_Neighbors.clear();
            for (uint32_t i = 0; i < m_Sources.size(); ++i)
            {
                if (std::isfinite(m_Xs[i]) && std::isfinite(m_Zs[i]))
                {
                    m_Neighbors.push_back(i);
                }
            }
            return;
        }

        float gridRadius = static_cast<float>(radius);
        if (gridRadius < radius)
        {
            gridRadius = std::nextafter(gridRadius, std::numeric_limits<float>::infinity());
        }
        m_Grid.QueryRadius(position.x, position.z, gridRadius, m_Neighbors);
    }

    void PerceptionService::GatherHearingPairs(Core::Container::VariableArray<Pair>& pairs, const BodySnapshot& listener,
                                              const Math::Vector3& ear, float hearingSensitivity) const
    {
        for (const auto& noise : m_ActiveNoises)
        {
            AddHearingPair(pairs, noise, ResolveNoiseTarget(noise.Event.SourceCollider), listener, ear, hearingSensitivity);
        }
        // 刺激源が移動しても音は発生位置に残るので、現在位置の格子では候補を絞らない。
        for (const auto& source : m_Sources)
        {
            if (source.MovementNoise.RemainingSeconds > 0.0f)
            {
                AddHearingPair(pairs, source.MovementNoise, source.Target, listener, ear, hearingSensitivity);
            }
        }
    }

    void PerceptionService::AddHearingPair(Core::Container::VariableArray<Pair>& pairs, const ActiveNoise& noise,
                                          const PerceptionTargetId& target, const BodySnapshot& listener,
                                          const Math::Vector3& ear, float hearingSensitivity) const
    {
        const auto& event = noise.Event;
        if ((listener.Target.ObjectId != 0 && target.ObjectId == listener.Target.ObjectId) ||
            (event.SourceCollider.IsValid() && std::ranges::contains(GetBodyColliders(listener), event.SourceCollider)))
        {
            return;
        }
        const auto& sound = m_Engine->GetAcoustics().GetSettings().GetClass(event.Kind);
        const double radius = ComputeHearingSearchRadius(m_Tuning.Hearing, m_Tuning.Stimulus,
            event.Loudness, sound.ReferenceDistanceM, hearingSensitivity);
        if (radius <= 0.0)
        {
            return;
        }
        if (radius < kMaxStimulusSearchRadiusMeters)
        {
            const double dx = static_cast<double>(event.Position.x) - ear.x;
            const double dz = static_cast<double>(event.Position.z) - ear.z;
            if (!(dx * dx + dz * dz <= radius * radius))
            {
                return;
            }
        }
        pairs.push_back({target, EPerceptionSense::Hearing, event.Position, event.Loudness,
            EstimateHearingPairCost(event.Position, ear), event.Kind, noise.Sequence});
    }

    uint32_t PerceptionService::BeginPerceiverUpdate(uint64_t id)
    {
        if (id == kPlayerHintWorkId)
        {
            return BeginHintUpdate();
        }
        auto& record = m_Memories.at(id);
        record.Pairs.clear();
        record.Detected.clear();
        record.bUpdateResolved = record.bResolved;
        if (!record.bResolved)
        {
            return 0;
        }
        // 最初の組の処理が次のステップに延びても、位置を取得した時点から数える。
        record.PendingObservationSeconds = 0.0f;
        record.Listener = record.Current;
        const auto& listener = record.Listener;
        record.Vision = MakePerceiverVisionTuning(m_Tuning.Vision, listener.FieldOfViewDegrees);
        GatherHearingPairs(record.Pairs, listener, listener.Eye, listener.HearingSensitivity);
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
            if (source.ScentStrength > 0.0f)
            {
                record.Pairs.push_back({source.Target, EPerceptionSense::Smell, source.Position, source.ScentStrength, GetSmellPairCost()});
            }
        }
        SortPairs(record.Pairs);
        return static_cast<uint32_t>(record.Pairs.size());
    }

    void PerceptionService::SortPairs(Core::Container::VariableArray<Pair>& pairs)
    {
        std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b)
        {
            return a.Target == b.Target && a.Sense == b.Sense ? a.NoiseSequence < b.NoiseSequence : StimulusLess(a, b);
        });
    }

    PerceptionWorkCost PerceptionService::GetPairCost(uint64_t id, uint32_t index) const
    {
        return id == kPlayerHintWorkId ? m_HintPairs[index].Cost : m_Memories.at(id).Pairs[index].Cost;
    }

    void PerceptionService::EvaluatePair(MemoryRecord& record, const Pair& pair)
    {
        const auto& listener = record.Listener;
        PerceivedStimulus stimulus{pair.Target, pair.Sense, 0.0f, pair.Source, true};
        switch (pair.Sense)
        {
        case EPerceptionSense::Vision:
        {
            // 更新が複数の固定ステップにまたがるので、範囲は必ずこの歩の収集結果から取る。
            const auto selfColliders = GetBodyColliders(record.Current);
            const auto* source = FindSource(pair.Target.ObjectId);
            const auto targetColliders = source ? GetBodyColliders(*source) :
                Core::Container::Span<const Core::Scene::ColliderHandle>{&pair.Target.Collider, pair.Target.Collider.IsValid() ? 1u : 0u};
            const size_t pairBegin = m_SightRequests.size();
            const auto& grass = GetGrassFieldSource();
            const auto& terrain = m_Engine->GetTerrainSystem();
            for (uint32_t pointIndex = 0; pointIndex < std::size(pair.TargetPoints); ++pointIndex)
            {
                const auto& point = pair.TargetPoints[pointIndex];
                const auto vision = EvaluateVisionPoint(listener.Eye, listener.Forward, point, &grass, &terrain, record.Vision);
                if (vision.Visibility > 0.0f)
                {
                    m_SightRequests.push_back({listener.Eye, point, selfColliders, targetColliders});
                    m_PendingSights.push_back({listener.Target.ObjectId, pair.Target, vision.Visibility, pointIndex, pairBegin});
                }
            }
            return;
        }
        case EPerceptionSense::Hearing:
        {
            const auto seed = MakeStimulusSeed(listener.Target.ObjectId, MakePerceptionSourceKey(pair.Target), pair.Sense);
            const HearingQuery query{pair.Source, listener.Eye, pair.Magnitude, pair.SoundClass, record.Wind, seed};
            const auto heard = EvaluateHearingStimulus(m_Engine->GetAcoustics(), query, listener.HearingSensitivity,
                m_Tuning.Hearing, m_Tuning.Stimulus);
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
        const auto& eye = record.Listener.Eye;
        memory.bHasObserverPosition = std::isfinite(eye.x) && std::isfinite(eye.y) && std::isfinite(eye.z);
        memory.ObserverPosition = memory.bHasObserverPosition ? eye : Math::Vector3{};
        memory.SinceObservationSeconds = record.PendingObservationSeconds;
        memory.SinceUpdateSeconds = 0.0f;
        ++memory.UpdateCount;
    }

    const Core::Entity* PerceptionService::FindHintOwner(const PlayerHintListener& listener)
    {
        if (listener.ObjectId != 0)
        {
            return m_Engine->GetWorld().FindEntityByObjectId(listener.ObjectId);
        }

        // コライダーだけで指定された聞き手の持ち主をワールドの木から探す。
        const auto queueChildren = [this](const Core::IUnknown& parent)
        {
            for (const auto* inner : parent.GetInners())
            {
                if (const auto* child = Core::CastTo<Core::Entity>(inner); child && !child->IsPendingDestroy())
                {
                    m_PendingEntities.push_back(child);
                }
            }
        };
        queueChildren(m_Engine->GetWorld());
        while (!m_PendingEntities.empty())
        {
            const auto* entity = m_PendingEntities.back();
            m_PendingEntities.pop_back();
            const bool bMatches = std::ranges::any_of(entity->GetInners(), [&listener](const Core::IUnknown* inner)
            {
                const auto* collider = Core::CastTo<Physics::ColliderComponent>(inner);
                return collider && collider->GetColliderHandle() == listener.Collider;
            });
            if (bMatches)
            {
                m_PendingEntities.clear();
                return entity;
            }
            queueChildren(*entity);
        }
        return nullptr;
    }

    PerceptionService::BodySnapshot PerceptionService::CollectHintBody(const PlayerHintListener& listener)
    {
        if (listener.ObjectId == 0 && !listener.Collider.IsValid())
        {
            return {};
        }
        // コライダーだけで指定された聞き手も、刺激源の子に付いたものなら持ち主を引ける。
        const auto id = listener.ObjectId != 0 ? listener.ObjectId : ResolveNoiseTarget(listener.Collider).ObjectId;
        if (id != 0)
        {
            if (const auto* source = FindSource(id))
            {
                return *source;
            }
            const auto record = m_Memories.find(id);
            if (record != m_Memories.end() && record->second.bResolved)
            {
                return record->second.Current;
            }
        }
        else
        {
            for (const auto& [perceiverId, record] : m_Memories)
            {
                if (record.bResolved && std::ranges::contains(GetBodyColliders(record.Current), listener.Collider))
                {
                    return record.Current;
                }
            }
        }
        if (const auto* owner = FindHintOwner(listener))
        {
            return CollectBody(*owner);
        }

        // Entity に結び付かない聞き手も、明示されたコライダーの音を除く。
        BodySnapshot body{{listener.ObjectId, listener.Collider}, m_BodyColliders.size()};
        if (listener.Collider.IsValid())
        {
            m_BodyColliders.push_back(listener.Collider);
            body.ColliderCount = 1;
        }
        return body;
    }

    uint32_t PerceptionService::BeginHintUpdate()
    {
        m_HintPairs.clear();
        m_HintCandidates.clear();
        const float dt = static_cast<float>(m_ElapsedSeconds - m_HintLastBeginSeconds);
        // 更新の合間に聞き手が交代した場合も、前の聞き手の平滑化を引き継がない。
        CancelHintUpdateIfListenerChanged();
        m_HintLastBeginSeconds = m_ElapsedSeconds;
        const auto* listener = m_HintSink ? m_HintSink->GetListener() : nullptr;
        if (!listener || !std::isfinite(listener->EarPosition.x) || !std::isfinite(listener->EarPosition.y) ||
            !std::isfinite(listener->EarPosition.z))
        {
            m_HintState = EHintUpdateState::NoListener;
            return 0;
        }

        m_HintState = EHintUpdateState::Ready;
        m_HintListener = *listener;
        m_HintListenerGeneration = m_HintSink->GetListenerGeneration();
        const auto self = CollectHintBody(m_HintListener);
        const auto& ear = m_HintListener.EarPosition;
        m_HintWind = GetWindSource().SampleWind(ear, m_ElapsedSeconds);
        m_HintWindFilter.Update(m_HintWind, dt, m_Tuning.Smell.WindFilterSeconds);

        GatherHearingPairs(m_HintPairs, self, ear, m_HintListener.HearingSensitivity);
        QueryNearbySources(ear, m_HintListener.SmellSensitivity);
        for (const auto index : m_Neighbors)
        {
            const auto& source = m_Sources[index];
            if (source.ScentStrength > 0.0f && source.Target.ObjectId != self.Target.ObjectId &&
                !std::ranges::contains(GetBodyColliders(self), source.Target.Collider))
            {
                m_HintPairs.push_back({source.Target, EPerceptionSense::Smell, source.Position, source.ScentStrength, GetSmellPairCost()});
            }
        }
        SortPairs(m_HintPairs);
        return static_cast<uint32_t>(m_HintPairs.size());
    }

    void PerceptionService::EvaluateHintPair(const Pair& pair)
    {
        const auto& ear = m_HintListener.EarPosition;
        const auto sourceId = MakePerceptionSourceKey(pair.Target);
        if (pair.Sense == EPerceptionSense::Hearing)
        {
            const auto seed = MakeStimulusSeed(m_HintListener.ObjectId, sourceId, pair.Sense);
            const HearingQuery query{pair.Source, ear, pair.Magnitude, pair.SoundClass, m_HintWind, seed};
            const auto heard = EvaluateHearingStimulus(m_Engine->GetAcoustics(), query, m_HintListener.HearingSensitivity,
                m_Tuning.Hearing, m_Tuning.Stimulus);
            if (heard.Strength > 0.0f)
            {
                m_HintCandidates.push_back({EHintKind::Sound, pair.Target, sourceId, heard.PerceivedDirection, heard.Strength});
            }
            return;
        }

        const SmellQuery query{pair.Source, ear, pair.Magnitude, m_HintWindFilter.Filtered};
        const auto smell = EvaluateSmellStimulus(query, m_HintListener.SmellSensitivity, m_Tuning.Smell, m_Tuning.Stimulus);
        if (smell.Strength > 0.0f)
        {
            const double dx = static_cast<double>(pair.Source.x) - ear.x;
            const double dz = static_cast<double>(pair.Source.z) - ear.z;
            const double distance = std::hypot(dx, dz);
            if (distance > 0.0)
            {
                const Math::Vector3 direction{static_cast<float>(dx / distance), 0.0f, static_cast<float>(dz / distance)};
                m_HintCandidates.push_back({EHintKind::Scent, pair.Target, sourceId, direction, smell.Strength});
            }
        }
    }

    void PerceptionService::CompleteHintUpdate(float dt)
    {
        CancelHintUpdateIfListenerChanged();
        if (m_HintState == EHintUpdateState::Cancelled)
        {
            return;
        }
        if (m_HintState == EHintUpdateState::NoListener)
        {
            m_HintTracker.Reset();
            m_HintWindFilter.Reset();
            m_HintTop.clear();
        }
        else
        {
            m_HintTracker.Update(m_HintCandidates, dt, m_Tuning.Hint, m_HintTop);
        }
        if (m_HintSink)
        {
            m_HintSink->Publish(m_HintTop, m_Tuning.Hint.BearingSectors);
        }
        m_HintCandidates.clear();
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
        m_BodyColliders.clear();
        GatherEmitters(world, dt);
        GatherListeners(world, dt);
        SyncHintListener();
        m_bProcessingWork = true;
        m_Scheduler.Step(dt, *this, m_Items);
        for (const auto& item : m_Items)
        {
            if (item.PerceiverId == kPlayerHintWorkId)
            {
                CancelHintUpdateIfListenerChanged();
                for (uint32_t i = item.PairBegin; i < item.PairEnd && m_HintState == EHintUpdateState::Ready; ++i)
                {
                    EvaluateHintPair(m_HintPairs[i]);
                }
                continue;
            }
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
                if (item.PerceiverId == kPlayerHintWorkId)
                {
                    CompleteHintUpdate(item.UpdateDeltaSeconds);
                    continue;
                }
                auto& record = m_Memories.at(item.PerceiverId);
                if (record.bUpdateResolved)
                {
                    CompleteUpdate(record, item.UpdateDeltaSeconds);
                }
            }
        }
        m_bProcessingWork = false;
        if (m_bPendingMemoryCleanup)
        {
            RemoveUnregisteredMemories(false);
            m_bPendingMemoryCleanup = false;
        }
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
