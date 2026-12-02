// 束縛で使う World・気象・Entity の参照を解決し、実行中の文脈を取得できるようにする。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include "Object/Entity.h"
#include "Object/World.h"

#include <angelscript.h>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        constexpr asPWORD kScriptBindingContextUserDataType = 0x4E534243u;

        uint32_t AdvanceGeneration(uint32_t generation)
        {
            ++generation;
            return generation == 0 ? 1 : generation;
        }
    }

    ScriptBindingContext::~ScriptBindingContext()
    {
        SetWorld(nullptr);
    }

    void ScriptBindingContext::SetWorld(World* world)
    {
        if (m_World == world)
        {
            return;
        }

        if (m_World != nullptr)
        {
            m_World->RemoveEntityRemovedListener(&ScriptBindingContext::HandleEntityRemoved, this);
        }
        ClearEntityHandles();

        m_World = world;
        if (m_World != nullptr)
        {
            m_World->AddEntityRemovedListener(&ScriptBindingContext::HandleEntityRemoved, this);
        }
    }

    World* ScriptBindingContext::GetWorld() const
    {
        return m_World;
    }

    void ScriptBindingContext::SetEnvironment(Environment::EnvironmentSystem* environment)
    {
        m_Environment = environment;
    }

    Environment::EnvironmentSystem* ScriptBindingContext::GetEnvironment() const
    {
        return m_Environment;
    }

    ScriptEntityRef ScriptBindingContext::MakeEntityRef(Entity* entity)
    {
        if (entity == nullptr || m_World == nullptr || entity->GetWorld() != m_World)
        {
            return {this, 0, 0};
        }

        const uint64_t key = reinterpret_cast<uintptr_t>(entity);
        const auto existing = m_EntityHandleIndices.find(key);
        if (existing != m_EntityHandleIndices.end())
        {
            const uint32_t index = existing->second;
            return {this, index, m_EntityHandles[index].Generation};
        }

        const bool bReuse = !m_FreeEntityHandles.empty();
        const auto count = m_EntityHandles.size();
        if (!bReuse)
        {
            if (count == UINT32_MAX)
            {
                return {this, 0, 0};
            }
            if (count == m_EntityHandles.capacity())
            {
                // 除去通知や表の初期化で確保せずに済むよう、全番号を戻せる容量を先に取る。
                const auto capacity = count + count / 2 + 1;
                m_FreeEntityHandles.reserve(capacity);
                m_EntityHandles.reserve(capacity);
            }
        }

        const uint32_t index = bReuse ? m_FreeEntityHandles.back() : static_cast<uint32_t>(count);
        m_EntityHandleIndices.emplace(key, index);
        if (bReuse)
        {
            m_FreeEntityHandles.pop_back();
        }
        else
        {
            m_EntityHandles.emplace_back();
        }

        EntityHandleEntry& entry = m_EntityHandles[index];
        entry.Target = entity;
        return {this, index, entry.Generation};
    }

    Entity* ScriptBindingContext::ResolveEntity(const ScriptEntityRef& reference) const
    {
        if (reference.Context != this || reference.Generation == 0 ||
            reference.HandleIndex >= m_EntityHandles.size() || m_World == nullptr)
        {
            return nullptr;
        }

        const EntityHandleEntry& entry = m_EntityHandles[reference.HandleIndex];
        Entity* entity = entry.Target;
        if (reference.Generation != entry.Generation || entity == nullptr || entity->GetWorld() != m_World)
        {
            return nullptr;
        }

        // 破棄予約が立った Entity とその子孫は、同期点を待たずに参照の対象から外す。
        for (const Entity* current = entity; current != nullptr; current = current->GetParentEntity())
        {
            if (current->IsPendingDestroy())
            {
                return nullptr;
            }
        }
        return entity;
    }

    void ScriptBindingContext::OnEntityRemoved(Entity& entity)
    {
        const auto existing = m_EntityHandleIndices.find(reinterpret_cast<uintptr_t>(&entity));
        if (existing == m_EntityHandleIndices.end())
        {
            return;
        }

        const uint32_t index = existing->second;
        EntityHandleEntry& entry = m_EntityHandles[index];
        entry.Generation = AdvanceGeneration(entry.Generation);
        entry.Target = nullptr;
        m_EntityHandleIndices.erase(existing);
        m_FreeEntityHandles.push_back(index);
    }

    void ScriptBindingContext::ClearEntityHandles()
    {
        m_EntityHandleIndices.clear();
        m_FreeEntityHandles.clear();
        for (uint32_t index = 0; index < m_EntityHandles.size(); ++index)
        {
            EntityHandleEntry& entry = m_EntityHandles[index];
            entry.Generation = AdvanceGeneration(entry.Generation);
            entry.Target = nullptr;
            m_FreeEntityHandles.push_back(index);
        }
    }

    void ScriptBindingContext::HandleEntityRemoved(void* user, Entity& entity)
    {
        static_cast<ScriptBindingContext*>(user)->OnEntityRemoved(entity);
    }

    void ScriptBindingContext::AttachToEngine(asIScriptEngine& engine)
    {
        engine.SetUserData(this, kScriptBindingContextUserDataType);
    }

    void ScriptBindingContext::DetachFromEngine(asIScriptEngine& engine)
    {
        engine.SetUserData(nullptr, kScriptBindingContextUserDataType);
    }

    ScriptBindingContext* ScriptBindingContext::FromActiveContext()
    {
        asIScriptContext* context = asGetActiveContext();
        if (context == nullptr)
        {
            return nullptr;
        }

        return FromPointer(context->GetEngine()->GetUserData(kScriptBindingContextUserDataType));
    }

    ScriptBindingContext* ScriptBindingContext::FromPointer(void* context)
    {
        return static_cast<ScriptBindingContext*>(context);
    }
} // namespace NorvesLib::Core::Scripting
