// 知覚者と刺激の登録簿、固定ステップで使う騒音・記憶・環境の借用を管理する。
#pragma once

#include "AI/Perception/EngineGrassFieldSource.h"
#include "AI/Perception/EngineWindSource.h"
#include "AI/Perception/IPerceptionService.h"
#include "AI/Perception/LineOfSightQuery.h"
#include "AI/Perception/PerceptionScheduler.h"
#include "AI/Perception/PerceptionTuning.h"
#include "AI/Perception/PlayerHintTracker.h"
#include "AI/Spatial/UniformGridHash.h"
#include "Container/Map.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"

namespace NorvesLib::Core
{
    class Entity;
    class World;
    namespace Engine
    {
        class Engine;
    }
}

namespace NorvesLib::Modules::AI
{
    class PerceiverComponent;
    class SteeringArchetypeCache;
    class StimulusEmitterComponent;
}

namespace NorvesLib::Modules::AI::Perception
{
#if NORVES_ENABLE_DEBUG_OUTPUT
    /// 直近の固定ステップで固体の遮蔽を照会した可視点ごとの視線と、その判定前の可視度・判定後の強さ。
    struct PerceptionSightLine
    {
        Math::Vector3 From, To;
        float Visibility;
        ELineOfSightResult Result;
        float Strength;
    };

    /// 騒音の発生位置、無風時の可聴半径（m）、消滅までの時間（秒）。
    struct PerceptionDebugNoise
    {
        Math::Vector3 Position;
        float Loudness, RemainingSeconds;
    };

    /// 知覚者の目の位置、前方、嗅覚に使う平滑化済みの風、視野の全角（度）。
    struct PerceptionDebugPerceiver
    {
        Math::Vector3 Eye, Forward, FilteredWind;
        float FieldOfViewDegrees;
    };
#endif

    struct ActiveNoise
    {
        NoiseEvent Event;
        float RemainingSeconds = 0.0f;
        uint64_t Sequence = 0;
    };

    class PerceptionService final : public IPerceptionService, private IPerceptionWorkSource
    {
    public:
        explicit PerceptionService(SteeringArchetypeCache& archetypes) : m_Archetypes(archetypes) {}

        void Initialize(Core::Engine::Engine& engine, const PerceptionTuning& tuning);
        void Reset();
        /// AIModule の PreFixedTick で呼ぶ固定ステップの知覚の処理。
        void Step(float dt);

        /// ここでは登録だけ行い、所有 Entity の番号が決まった最初の固定ステップで記憶と更新の仕事を作る。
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
        void SetPlayerHintSink(PlayerHintSink* sink) override;
        const IGrassFieldSource& GetGrassFieldSource() const;
        const IWindSource& GetWindSource() const;
        const PerceptionTuning& GetTuning() const { return m_Tuning; }

#if NORVES_ENABLE_DEBUG_OUTPUT
        Core::Container::Span<const PerceptionSightLine> GetDebugSightLines() const { return m_DebugSightLines; }
        void GetDebugAudibleNoises(Core::Container::VariableArray<PerceptionDebugNoise>& out) const;
        void GetDebugPerceivers(Core::Container::VariableArray<PerceptionDebugPerceiver>& out) const;
#endif

    private:
        /// 体の代表は先頭のコライダー。配列の範囲は収集した固定ステップでだけ使う。
        struct BodySnapshot
        {
            PerceptionTargetId Target;
            size_t ColliderBegin = 0, ColliderCount = 0;
        };

        /// 子のコライダーで発生した騒音も、視覚・嗅覚と同じ対象に結び付ける。
        struct ColliderTarget
        {
            Core::Scene::ColliderHandle Collider;
            PerceptionTargetId Target;
        };

        struct EmitterSnapshot : BodySnapshot
        {
            Math::Vector3 Position, PointHeights;
            float ScentStrength, NoiseCoefficient, SurfaceDb;
            float Speed = 0.0f;
            ActiveNoise MovementNoise;
        };

        struct ListenerSnapshot : BodySnapshot
        {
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
            Math::Vector3 TargetPoints[3]{};
        };

        /// 同じ添字の視線要求に対応する可視点。同じ組の点は連続して並ぶ。
        struct PendingSight
        {
            uint64_t PerceiverId;
            PerceptionTargetId Target;
            float Visibility;
            uint32_t PointIndex;
            size_t PairBegin; // 組の最初の要求の添字を、一括照会内の組番号として使う。
        };

        struct DetectedStimulus : PerceivedStimulus
        {
            uint64_t NoiseSequence = 0;
        };

        struct TargetLess
        {
            bool operator()(const PerceptionTargetId& a, const PerceptionTargetId& b) const { return IsPerceptionTargetLess(a, b); }
        };

        struct MemoryRecord
        {
            PerceptionMemory Memory;
            Core::Container::String LastArchetypePath;
            ListenerSnapshot Current{}, Listener{};
            VisionTuning Vision;
            bool bResolved = false, bUpdateResolved = false;
            float UpdateHz = 0.0f;
            float PendingObservationSeconds = 0.0f; ///< 処理中の更新で観測を始めてからの秒数。
            double LastBeginSeconds = 0.0;
            WindDirectionFilter WindFilter;
            Math::Vector3 Wind;
            Core::Container::VariableArray<Pair> Pairs;
            Core::Container::VariableArray<DetectedStimulus> Detected;
            Core::Container::Map<PerceptionTargetId, AwarenessState, TargetLess> Awareness;
        };

        enum class EHintUpdateState : uint8_t { Cancelled, NoListener, Ready };

        uint32_t BeginPerceiverUpdate(uint64_t id) override;
        PerceptionWorkCost GetPairCost(uint64_t id, uint32_t index) const override;
        BodySnapshot CollectBody(const Core::Entity& owner);
        BodySnapshot CollectHintBody(const PlayerHintListener& listener);
        const Core::Entity* FindHintOwner(const PlayerHintListener& listener);
        Core::Container::Span<const Core::Scene::ColliderHandle> GetBodyColliders(const BodySnapshot& body) const;
        const EmitterSnapshot* FindSource(uint64_t objectId) const;
        void GatherEmitters(const Core::World& world, float dt);
        void GatherListeners(const Core::World& world, float dt);
        bool HasPerceiver(uint64_t id) const;
        void RemoveUnregisteredMemories(bool bOnlyUnresolved);
        void EvaluatePair(MemoryRecord& record, const Pair& pair);
        PerceptionTargetId ResolveNoiseTarget(Core::Scene::ColliderHandle collider) const;
        void QueryNearbySources(const Math::Vector3& position, float smellSensitivity);
        void GatherHearingPairs(Core::Container::VariableArray<Pair>& pairs, const BodySnapshot& listener,
                                const Math::Vector3& ear, float hearingSensitivity) const;
        void AddHearingPair(Core::Container::VariableArray<Pair>& pairs, const ActiveNoise& noise, const PerceptionTargetId& target,
                            const BodySnapshot& listener, const Math::Vector3& ear, float hearingSensitivity) const;
        static void SortPairs(Core::Container::VariableArray<Pair>& pairs);
        /// 聞き手と刺激を開始時に控え、知覚者と共通の固定歩予算でヒントを評価する。
        uint32_t BeginHintUpdate();
        void SyncHintListener();
        void CancelHintUpdate();
        void CancelHintUpdateIfListenerChanged();
        void EvaluateHintPair(const Pair& pair);
        void CompleteHintUpdate(float dt);
        void ResolveSightLines();
        void CompleteUpdate(MemoryRecord& record, float dt);

        SteeringArchetypeCache& m_Archetypes;
        Core::Engine::Engine* m_Engine = nullptr;
        PerceptionTuning m_Tuning;
        EngineGrassFieldSource m_EngineGrass;
        EngineWindSource m_EngineWind;
        const IGrassFieldSource* m_GrassSource = nullptr;
        const IWindSource* m_WindSource = nullptr;
        Core::Container::VariableArray<PerceiverComponent*> m_Perceivers;
        Core::Container::VariableArray<StimulusEmitterComponent*> m_Emitters;
        Core::Container::VariableArray<ActiveNoise> m_ActiveNoises;
        PlayerHintSink* m_HintSink = nullptr;
        const PlayerHintSink* m_ObservedHintSink = nullptr;
        uint32_t m_ObservedHintListenerGeneration = 0;
        PlayerHintTracker m_HintTracker;
        WindDirectionFilter m_HintWindFilter;
        double m_HintLastBeginSeconds = 0.0;
        EHintUpdateState m_HintState = EHintUpdateState::Cancelled;
        PlayerHintListener m_HintListener;
        uint32_t m_HintListenerGeneration = 0;
        Math::Vector3 m_HintWind;
        Core::Container::VariableArray<Pair> m_HintPairs;
        Core::Container::VariableArray<PlayerHintCandidate> m_HintCandidates;
        Core::Container::VariableArray<PlayerHintSource> m_HintTop;
        // 知覚者番号順に保持し、他の知覚者の追加・解除をまたいで記憶のアドレスを保つ。
        Core::Container::Map<uint64_t, MemoryRecord> m_Memories;
        PerceptionScheduler m_Scheduler;
        bool m_bProcessingWork = false;
        bool m_bPendingMemoryCleanup = false;
        Spatial::UniformGridHash m_Grid;
        Core::Container::VariableArray<EmitterSnapshot> m_Sources, m_PreviousSources;
        float m_MaxScentStrength = 0.0f;
        // 視線要求に範囲を貸す前に、全員の体を集め終える。
        Core::Container::VariableArray<Core::Scene::ColliderHandle> m_BodyColliders;
        Core::Container::VariableArray<const Core::Entity*> m_PendingEntities;
        Core::Container::VariableArray<ColliderTarget> m_ColliderTargets;
        Core::Container::VariableArray<float> m_Xs, m_Zs;
        Core::Container::VariableArray<uint32_t> m_Neighbors;
        Core::Container::VariableArray<PerceptionWorkItem> m_Items;
        LineOfSightQuery m_LineOfSight;
        Core::Container::VariableArray<LineOfSightRequest> m_SightRequests;
        Core::Container::VariableArray<PendingSight> m_PendingSights;
        Core::Container::VariableArray<ELineOfSightResult> m_SightResults;
#if NORVES_ENABLE_DEBUG_OUTPUT
        Core::Container::VariableArray<PerceptionSightLine> m_DebugSightLines;
#endif
        Core::Container::VariableArray<PerceivedStimulus> m_NextStimuli;
        double m_ElapsedSeconds = 0.0;
        uint64_t m_NoiseSequence = 0;
    };
}
