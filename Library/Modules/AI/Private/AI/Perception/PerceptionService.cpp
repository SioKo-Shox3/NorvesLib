// 知覚者と刺激を解決し、騒音の受理と知覚の記憶の検索を行う。
#include "AI/Perception/PerceptionService.h"

#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "Engine/Engine.h"
#include "Object/Entity.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        constexpr size_t kMaxActiveNoises = 1024;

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
                RemoveMemory(id);
            }
        }
        else
        {
            // Entity から先に外された場合も、登録者がいなくなった記憶を取り除く。
            const auto unused = std::remove_if(m_Memories.begin(), m_Memories.end(),
                [&hasPerceiver](const auto& record) { return !hasPerceiver(record->PerceiverObjectId); });
            m_Memories.erase(unused, m_Memories.end());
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
        m_ActiveNoises.push_back({event, event.Lifetime});
        return true;
    }

    size_t PerceptionService::LowerBoundMemory(uint64_t id) const
    {
        const auto it = std::lower_bound(m_Memories.begin(), m_Memories.end(), id,
            [](const auto& record, uint64_t key) { return record->PerceiverObjectId < key; });
        return static_cast<size_t>(it - m_Memories.begin());
    }

    const PerceptionMemory* PerceptionService::FindMemory(uint64_t perceiverObjectId) const
    {
        const size_t index = LowerBoundMemory(perceiverObjectId);
        if (index == m_Memories.size() || m_Memories[index]->PerceiverObjectId != perceiverObjectId)
        {
            return nullptr;
        }
        const auto& memory = m_Memories[index]->Memory;
        return memory.UpdateCount > 0 ? &memory : nullptr;
    }

    PerceptionMemory& PerceptionService::GetOrAddMemory(uint64_t id)
    {
        const size_t index = LowerBoundMemory(id);
        if (index == m_Memories.size() || m_Memories[index]->PerceiverObjectId != id)
        {
            auto record = Core::Container::MakeUnique<MemoryRecord>();
            record->PerceiverObjectId = id;
            m_Memories.insert(m_Memories.begin() + index, std::move(record));
        }
        return m_Memories[index]->Memory;
    }

    void PerceptionService::RemoveMemory(uint64_t id)
    {
        const size_t index = LowerBoundMemory(id);
        if (index < m_Memories.size() && m_Memories[index]->PerceiverObjectId == id)
        {
            m_Memories.erase(m_Memories.begin() + index);
        }
    }

    const IGrassFieldSource& PerceptionService::GetGrassFieldSource() const
    {
        return m_GrassSource ? *m_GrassSource : m_EngineGrass;
    }

    const IWindSource& PerceptionService::GetWindSource() const
    {
        return m_WindSource ? *m_WindSource : m_EngineWind;
    }

    void PerceptionService::Step(float dt)
    {
        (void)dt;
    }
}
