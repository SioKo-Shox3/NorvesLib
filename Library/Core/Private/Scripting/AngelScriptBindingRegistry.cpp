// AngelScript へ宣言を登録し、失敗した宣言と出どころをログに出す。
#include "AngelScriptBindingRegistry.h"

#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Scripting
{
    AngelScriptBindingRegistry::AngelScriptBindingRegistry(asIScriptEngine& engine, const char* source)
        : m_Engine(engine)
        , m_Source(source)
    {
    }

    AngelScriptBindingRegistry::~AngelScriptBindingRegistry()
    {
        SetDefaultNamespace("");
    }

    asIScriptEngine* AngelScriptBindingRegistry::GetEngine()
    {
        return &m_Engine;
    }

    bool AngelScriptBindingRegistry::SetDefaultNamespace(const char* nameSpace)
    {
        return CheckResult(m_Engine.SetDefaultNamespace(nameSpace), "-", nameSpace);
    }

    bool AngelScriptBindingRegistry::RegisterObjectType(const char* name, int byteSize, asDWORD flags)
    {
        return CheckResult(m_Engine.RegisterObjectType(name, byteSize, flags), name, name);
    }

    bool AngelScriptBindingRegistry::RegisterObjectProperty(const char* objectName, const char* declaration, int byteOffset)
    {
        return CheckResult(m_Engine.RegisterObjectProperty(objectName, declaration, byteOffset), objectName, declaration);
    }

    bool AngelScriptBindingRegistry::RegisterObjectMethod(const char* objectName, const char* declaration,
                                                          const asSFuncPtr& function, asDWORD callConvention,
                                                          void* auxiliary)
    {
        return CheckResult(m_Engine.RegisterObjectMethod(objectName, declaration, function, callConvention, auxiliary),
                           objectName, declaration);
    }

    bool AngelScriptBindingRegistry::RegisterObjectBehaviour(const char* objectName, asEBehaviours behaviour,
                                                             const char* declaration, const asSFuncPtr& function,
                                                             asDWORD callConvention, void* auxiliary)
    {
        return CheckResult(m_Engine.RegisterObjectBehaviour(objectName, behaviour, declaration, function,
                                                            callConvention, auxiliary),
                           objectName, declaration);
    }

    bool AngelScriptBindingRegistry::RegisterGlobalFunction(const char* declaration, const asSFuncPtr& function,
                                                            asDWORD callConvention, void* auxiliary)
    {
        return CheckResult(m_Engine.RegisterGlobalFunction(declaration, function, callConvention, auxiliary),
                           "-", declaration);
    }

    bool AngelScriptBindingRegistry::RegisterGlobalProperty(const char* declaration, void* pointer)
    {
        return CheckResult(m_Engine.RegisterGlobalProperty(declaration, pointer), "-", declaration);
    }

    bool AngelScriptBindingRegistry::RegisterEnum(const char* typeName)
    {
        return CheckResult(m_Engine.RegisterEnum(typeName), typeName, typeName);
    }

    bool AngelScriptBindingRegistry::RegisterEnumValue(const char* typeName, const char* valueName, int value)
    {
        const int result = m_Engine.RegisterEnumValue(typeName, valueName, value);
        if (result >= 0)
        {
            return true;
        }

        ++m_FailureCount;
        NORVES_LOG_ERROR("Scripting", "スクリプトの宣言を登録できません: 出どころ=%s 型=%s 宣言=\"%s=%d\" code=%d",
                         m_Source.c_str(), typeName ? typeName : "-", valueName ? valueName : "", value, result);
        return false;
    }

    bool AngelScriptBindingRegistry::RegisterFuncdef(const char* declaration)
    {
        return CheckResult(m_Engine.RegisterFuncdef(declaration), "-", declaration);
    }

    uint32_t AngelScriptBindingRegistry::GetFailureCount() const
    {
        return m_FailureCount;
    }

    bool AngelScriptBindingRegistry::CheckResult(int result, [[maybe_unused]] const char* typeName,
                                                  [[maybe_unused]] const char* declaration)
    {
        if (result >= 0)
        {
            return true;
        }

        ++m_FailureCount;
        NORVES_LOG_ERROR("Scripting", "スクリプトの宣言を登録できません: 出どころ=%s 型=%s 宣言=\"%s\" code=%d",
                         m_Source.c_str(), typeName ? typeName : "-", declaration ? declaration : "", result);
        return false;
    }
} // namespace NorvesLib::Core::Scripting
