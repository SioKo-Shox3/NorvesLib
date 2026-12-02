// スクリプトの束縛で使う参照型、解決の文脈、登録の入口を宣言する。
#pragma once

#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"

#include <cstdint>

class asIScriptEngine;

namespace NorvesLib::Core
{
    class Entity;
    class IScriptBindingRegistry;
    class World;

    namespace Environment
    {
        class EnvironmentSystem;
    }
}

namespace NorvesLib::Core::Scripting
{
    struct ScriptEntityRef
    {
        void* Context;
        uint32_t HandleIndex;
        uint32_t Generation;
    };

    struct ScriptEnvironmentRef
    {
        void* Context;
    };

    class ScriptBindingContext
    {
    public:
        ScriptBindingContext() = default;
        ~ScriptBindingContext();
        ScriptBindingContext(const ScriptBindingContext&) = delete;
        ScriptBindingContext& operator=(const ScriptBindingContext&) = delete;

        void SetWorld(World* world);
        World* GetWorld() const;
        void SetEnvironment(Environment::EnvironmentSystem* environment);
        Environment::EnvironmentSystem* GetEnvironment() const;


        /// 文脈の World に属する Entity の参照を作る。同じ Entity には同じ番号を使う。
        ScriptEntityRef MakeEntityRef(Entity* entity);
        /// 参照を解決する。Entity やその祖先に破棄予約があれば無効とする。
        Entity* ResolveEntity(const ScriptEntityRef& reference) const;
        /// World から除かれた Entity の参照を無効にし、その番号を再利用できるようにする。
        void OnEntityRemoved(Entity& entity);
        /// 発行済みの参照をすべて無効にし、全番号を再利用できるようにする。
        void ClearEntityHandles();

        void AttachToEngine(asIScriptEngine& engine);
        void DetachFromEngine(asIScriptEngine& engine);
        static ScriptBindingContext* FromActiveContext();
        static ScriptBindingContext* FromPointer(void* context);

    private:
        struct EntityHandleEntry
        {
            Entity* Target = nullptr;
            uint32_t Generation = 1;
        };

        static void HandleEntityRemoved(void* user, Entity& entity);

        World* m_World = nullptr;
        Environment::EnvironmentSystem* m_Environment = nullptr;
        Container::VariableArray<EntityHandleEntry> m_EntityHandles;
        Container::VariableArray<uint32_t> m_FreeEntityHandles;
        Container::UnorderedMap<uint64_t, uint32_t> m_EntityHandleIndices;
    };

    bool RegisterScriptCoreBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptMathBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptEntityBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptInputBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptQueryBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
} // namespace NorvesLib::Core::Scripting
