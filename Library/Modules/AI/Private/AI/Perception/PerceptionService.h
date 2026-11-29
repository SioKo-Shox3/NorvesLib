// 知覚者と刺激の登録簿、固定ステップで使う騒音・記憶・環境の借用を管理する。
#pragma once

#include "AI/Perception/EngineGrassFieldSource.h"
#include "AI/Perception/EngineWindSource.h"
#include "AI/Perception/IPerceptionService.h"
#include "AI/Perception/PerceptionScheduler.h"
#include "AI/Perception/PerceptionTuning.h"
#include "AI/Spatial/UniformGridHash.h"
#include "Container/Map.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core
{
    class World;
    namespace Engine
    {
        class Engine;
    }
}

namespace NorvesLib::Modules::AI
{
    class PerceiverComponent;
    class StimulusEmitterComponent;
}

namespace NorvesLib::Modules::AI::Perception
{
    struct ActiveNoise
    {
        NoiseEvent Event;
        float RemainingSeconds = 0.0f;
        uint64_t Sequence = 0;
    };

    class PerceptionService final : public IPerceptionService, private IPerceptionWorkSource
    {
    public:
        void Initialize(Core::Engine::Engine& engine, const PerceptionTuning& tuning);
        void Reset();
        /// AIModule の PreFixedTick で呼ぶ固定ステップの知覚の処理。
        void Step(float dt);

        void RegisterPerceiver(PerceiverComponent& perceiver);
        void UnregisterPerceiver(PerceiverComponent& perceiver);
        void RegisterEmitter(StimulusEmitterComponent& emitter);
        void UnregisterEmitter(StimulusEmitterComponent& emitter);
        PerceiverComponent* ResolvePerceiver(size_t index, const Core::World& world) const;
        StimulusEmitterComponent* ResolveEmitter(size_t index, const Core::World& world) const;
        uint32_t GetPerceiverCount() const override { return static_cast<uint32_t>(m_Perceivers.size()); }
        uint32_t GetEmitterCount() const override { return static_cast<uint32_t>(m_Emitters.size()); }

        bool Submit(const NoiseEvent& event) override;
        Core::Container::Span<const ActiveNoise> GetActiveNoises() const { return m_ActiveNoises; }
        const PerceptionMemory* FindMemory(uint64_t perceiverObjectId) const override;

        void SetGrassFieldSource(const IGrassFieldSource* source) override { m_GrassSource = source; }
        void SetWindSource(const IWindSource* source) override { m_WindSource = source; }
        const IGrassFieldSource& GetGrassFieldSource() const;
        const IWindSource& GetWindSource() const;
        const PerceptionTuning& GetTuning() const { return m_Tuning; }

    private:
        struct EmitterSnapshot
        {
            PerceptionTargetId Target;
            Math::Vector3 Position, PointHeights;
            float ScentStrength, NoiseCoefficient, SurfaceDb;
            float Speed = 0.0f;
            ActiveNoise MovementNoise;
        };

        struct ListenerSnapshot
        {
            PerceptionTargetId Target;
            Math::Vector3 Position, Forward, Eye;
            float VisionSensitivity, HearingSensitivity, SmellSensitivity, FieldOfViewDegrees;
        };

        struct Pair
        {
            PerceptionTargetId Target;
            EPerceptionSense Sense;
            Math::Vector3 Source;
            float Magnitude; // 音の可聴半径または匂いの強さ。
            PerceptionWorkCost Cost;
            Core::Scene::ESoundClass SoundClass{};
            uint64_t NoiseSequence = 0;
        };

        struct TargetLess
        {
            bool operator()(const PerceptionTargetId& a, const PerceptionTargetId& b) const { return IsPerceptionTargetLess(a, b); }
        };

        struct MemoryRecord
        {
            PerceptionMemory Memory;
            ListenerSnapshot Current{}, Listener{};
            bool bResolved = false, bUpdateResolved = false;
            float UpdateHz = 0.0f;
            double LastBeginSeconds = 0.0;
            WindDirectionFilter WindFilter;
            Math::Vector3 Wind;
            Core::Container::VariableArray<Pair> Pairs;
            Core::Container::VariableArray<PerceivedStimulus> Detected;
            Core::Container::Map<PerceptionTargetId, AwarenessState, TargetLess> Awareness;
        };

        uint32_t BeginPerceiverUpdate(uint64_t id) override;
        PerceptionWorkCost GetPairCost(uint64_t id, uint32_t index) const override;
        void GatherEmitters(const Core::World& world, float dt);
        void GatherListeners(const Core::World& world, float dt);
        void EvaluatePair(MemoryRecord& record, const Pair& pair);
        void CompleteUpdate(MemoryRecord& record, float dt);

        Core::Engine::Engine* m_Engine = nullptr;
        PerceptionTuning m_Tuning;
        EngineGrassFieldSource m_EngineGrass;
        EngineWindSource m_EngineWind;
        const IGrassFieldSource* m_GrassSource = nullptr;
        const IWindSource* m_WindSource = nullptr;
        Core::Container::VariableArray<PerceiverComponent*> m_Perceivers;
        Core::Container::VariableArray<StimulusEmitterComponent*> m_Emitters;
        Core::Container::VariableArray<ActiveNoise> m_ActiveNoises;
        // 知覚者番号順に保持し、他の知覚者の追加・解除をまたいで記憶のアドレスを保つ。
        Core::Container::Map<uint64_t, MemoryRecord> m_Memories;
        PerceptionScheduler m_Scheduler;
        Spatial::UniformGridHash m_Grid;
        Core::Container::VariableArray<EmitterSnapshot> m_Sources, m_PreviousSources;
        Core::Container::VariableArray<PerceptionTargetId> m_ColliderTargets;
        Core::Container::VariableArray<float> m_Xs, m_Zs;
        Core::Container::VariableArray<uint32_t> m_Neighbors;
        Core::Container::VariableArray<PerceptionWorkItem> m_Items;
        Core::Container::VariableArray<PerceivedStimulus> m_NextStimuli;
        double m_ElapsedSeconds = 0.0;
        uint64_t m_NoiseSequence = 0;
    };
}
