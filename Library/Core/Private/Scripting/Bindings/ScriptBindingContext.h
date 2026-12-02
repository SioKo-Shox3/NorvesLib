// スクリプトの束縛で使う参照型、解決の文脈、登録の入口を宣言する。
#pragma once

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
        uint32_t SlotIndex;
        uint32_t Generation;
    };

    struct ScriptEnvironmentRef
    {
        void* Context;
    };

    class ScriptBindingContext
    {
    public:
        using EntityResolver = bool (*)(void* owner, const ScriptEntityRef& reference, Entity*& outEntity);

        void SetWorld(World* world);
        World* GetWorld() const;
        void SetEnvironment(Environment::EnvironmentSystem* environment);
        Environment::EnvironmentSystem* GetEnvironment() const;

        void SetEntityResolver(EntityResolver resolver, void* owner);
        Entity* ResolveEntity(const ScriptEntityRef& reference) const;

        void AttachToEngine(asIScriptEngine& engine);
        void DetachFromEngine(asIScriptEngine& engine);
        static ScriptBindingContext* FromActiveContext();
        static ScriptBindingContext* FromPointer(void* context);

    private:
        World* m_World = nullptr;
        Environment::EnvironmentSystem* m_Environment = nullptr;
        EntityResolver m_EntityResolver = nullptr;
        void* m_EntityResolverOwner = nullptr;
    };

    bool RegisterScriptCoreBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptMathBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptEntityBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptInputBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptQueryBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
} // namespace NorvesLib::Core::Scripting
