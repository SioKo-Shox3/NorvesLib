// 知覚者と刺激の登録簿、固定ステップで使う騒音・記憶・環境の借用を管理する。
#pragma once

#include "AI/Perception/EngineGrassFieldSource.h"
#include "AI/Perception/EngineWindSource.h"
#include "AI/Perception/IPerceptionService.h"
#include "AI/Perception/PerceptionTuning.h"
#include "Container/PointerTypes.h"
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
        float RemainingSeconds;
    };

    class PerceptionService final : public IPerceptionService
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
        struct MemoryRecord
        {
            uint64_t PerceiverObjectId;
            PerceptionMemory Memory;
        };
        size_t LowerBoundMemory(uint64_t id) const;
        PerceptionMemory& GetOrAddMemory(uint64_t id);
        void RemoveMemory(uint64_t id);

        Core::Engine::Engine* m_Engine = nullptr;
        PerceptionTuning m_Tuning;
        EngineGrassFieldSource m_EngineGrass;
        EngineWindSource m_EngineWind;
        const IGrassFieldSource* m_GrassSource = nullptr;
        const IWindSource* m_WindSource = nullptr;
        Core::Container::VariableArray<PerceiverComponent*> m_Perceivers;
        Core::Container::VariableArray<StimulusEmitterComponent*> m_Emitters;
        Core::Container::VariableArray<ActiveNoise> m_ActiveNoises;
        // 他の知覚者を解除しても、貸し出した記憶のアドレスを保つ。
        Core::Container::VariableArray<Core::Container::TUniquePtr<MemoryRecord>> m_Memories;
    };
}
