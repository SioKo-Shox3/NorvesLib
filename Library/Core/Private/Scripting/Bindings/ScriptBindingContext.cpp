// 束縛で使う World・気象・Entity の参照を解決し、実行中の文脈を取得できるようにする。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include <angelscript.h>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        constexpr asPWORD kScriptBindingContextUserDataType = 0x4E534243u;
    }

    void ScriptBindingContext::SetWorld(World* world)
    {
        m_World = world;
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

    void ScriptBindingContext::SetEntityResolver(EntityResolver resolver, void* owner)
    {
        m_EntityResolver = resolver;
        m_EntityResolverOwner = owner;
    }

    Entity* ScriptBindingContext::ResolveEntity(const ScriptEntityRef& reference) const
    {
        if (reference.Context != this || m_EntityResolver == nullptr)
        {
            return nullptr;
        }

        Entity* entity = nullptr;
        return m_EntityResolver(m_EntityResolverOwner, reference, entity) ? entity : nullptr;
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
