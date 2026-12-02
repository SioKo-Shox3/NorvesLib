// EntityRef と World 名前空間の束縛を登録する。
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"

#include "Component/AnimatorComponent.h"
#include "Component/SocketAttachmentComponent.h"
#include "Object/Entity.h"
#include "Scripting/ScriptBindingRegistry.h"

#include <string>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        Entity* ResolveEntity(const ScriptEntityRef* reference)
        {
            if (reference == nullptr)
            {
                return nullptr;
            }

            ScriptBindingContext* context = ScriptBindingContext::FromPointer(reference->Context);
            return context != nullptr ? context->ResolveEntity(*reference) : nullptr;
        }

        ScriptEnvironmentRef EntityRefGetEnvironment(const ScriptEntityRef* reference)
        {
            return ScriptEnvironmentRef{reference != nullptr ? reference->Context : nullptr};
        }

        bool EntityRefIsValid(const ScriptEntityRef* reference)
        {
            return ResolveEntity(reference) != nullptr;
        }

        ScriptVector3 EntityRefGetPosition(const ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                return MakeScriptVector3(entity->GetPosition());
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("EntityRef is no longer valid");
            }
            return ScriptVector3{};
        }

        bool EntityRefSetPosition(const ScriptVector3& position, ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                entity->SetPosition(MakeMathVector3(position));
                return true;
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("EntityRef is no longer valid");
            }
            return false;
        }

        Component::SocketAttachmentComponent* ResolveAttachment(ScriptEntityRef* reference)
        {
            Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return nullptr;
            }

            auto* attachment = entity->GetComponent<Component::SocketAttachmentComponent>();
            return attachment && !attachment->IsPendingDestroy() ? attachment : nullptr;
        }

        bool EntityRefSetHoldProfile(uint32_t index, ScriptEntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            return attachment && attachment->SetProfileByIndex(index);
        }

        bool EntityRefDetachHold(ScriptEntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            if (!attachment)
            {
                return false;
            }

            attachment->Detach();
            return true;
        }

        Component::AnimatorComponent* ResolveAnimator(ScriptEntityRef* reference)
        {
            Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return nullptr;
            }

            auto* animator = entity->GetComponent<Component::AnimatorComponent>();
            return animator && !animator->IsPendingDestroy() ? animator : nullptr;
        }

        bool EntityRefSetAnimFloat(uint32_t index, float value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetFloat(index, value);
        }

        bool EntityRefSetAnimInt(uint32_t index, int32_t value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetInt(index, value);
        }

        bool EntityRefSetAnimBool(uint32_t index, bool value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetBool(index, value);
        }

        bool EntityRefSetAnimTrigger(uint32_t index, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetTrigger(index);
        }

        ScriptQuaternion EntityRefGetRotation(const ScriptEntityRef* reference)
        {
            const Entity* entity = ResolveEntity(reference);
            return MakeScriptQuaternion(entity ? entity->GetRotation() : Math::Quaternion::Identity);
        }

        bool EntityRefSetRotation(const ScriptQuaternion& rotation, ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                entity->SetRotation(MakeMathQuaternion(rotation));
                return true;
            }
            return false;
        }

        std::string EntityRefGetName(const ScriptEntityRef* reference)
        {
            const Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return {};
            }

            const Container::String& name = *entity->getName();
            return std::string(name.c_str(), name.size());
        }

        ScriptEntityRef WorldSpawn(const std::string& path, const ScriptVector3& position,
                                   const ScriptQuaternion& rotation)
        {
            const Container::String scenePath(path);
            auto* context = ScriptBindingContext::FromActiveContext();
            if (context == nullptr)
            {
                return {};
            }

            Entity* entity = context->SpawnSceneFile(scenePath, MakeMathVector3(position), MakeMathQuaternion(rotation));
            return context->MakeEntityRef(entity);
        }

        ScriptEntityRef WorldFind(const std::string& name)
        {
            const Container::String entityName(name);
            auto* context = ScriptBindingContext::FromActiveContext();
            return context ? context->MakeEntityRef(context->FindEntityByName(entityName)) : ScriptEntityRef{};
        }

        bool WorldDestroy(const ScriptEntityRef& reference)
        {
            auto* context = ScriptBindingContext::FromActiveContext();
            Entity* entity = context ? context->ResolveEntity(reference) : nullptr;
            if (entity == nullptr)
            {
                return false;
            }

            entity->MarkForDestroy();
            return true;
        }
    }

    bool RegisterScriptEntityBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        const bool bRegisteredEntityRef =
               registry.RegisterObjectType("EntityRef", sizeof(ScriptEntityRef),
                                           asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptEntityRef>()) &&
               registry.RegisterObjectMethod("EntityRef", "EnvironmentRef GetEnvironment() const",
                                             asFUNCTION(EntityRefGetEnvironment), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool IsValid() const",
                                             asFUNCTION(EntityRefIsValid), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "Vector3 GetPosition() const",
                                             asFUNCTION(EntityRefGetPosition), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetPosition(const Vector3 &in)",
                                             asFUNCTION(EntityRefSetPosition), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimFloatByIndex(uint, float)",
                                             asFUNCTION(EntityRefSetAnimFloat), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimIntByIndex(uint, int)",
                                             asFUNCTION(EntityRefSetAnimInt), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimBoolByIndex(uint, bool)",
                                             asFUNCTION(EntityRefSetAnimBool), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimTriggerByIndex(uint)",
                                             asFUNCTION(EntityRefSetAnimTrigger), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetHoldProfileByIndex(uint)",
                                             asFUNCTION(EntityRefSetHoldProfile), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool DetachHeldItem()",
                                             asFUNCTION(EntityRefDetachHold), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "Quaternion GetRotation() const",
                                             asFUNCTION(EntityRefGetRotation), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetRotation(const Quaternion &in)",
                                             asFUNCTION(EntityRefSetRotation), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "string GetName() const",
                                             asFUNCTION(EntityRefGetName), asCALL_CDECL_OBJLAST);

        const bool bRegisteredWorld = bRegisteredEntityRef && registry.SetDefaultNamespace("World") &&
            registry.RegisterGlobalFunction("EntityRef Spawn(const string &in path, const Vector3 &in position, const Quaternion &in rotation)",
                                            asFUNCTION(WorldSpawn), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("EntityRef Find(const string &in name)",
                                            asFUNCTION(WorldFind), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool Destroy(const EntityRef &in entity)",
                                            asFUNCTION(WorldDestroy), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegisteredWorld;
    }
} // namespace NorvesLib::Core::Scripting
