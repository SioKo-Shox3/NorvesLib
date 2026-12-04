// AngelScript に宣言を登録し、失敗の出どころを記録する実装を宣言する。
#pragma once

#include "Container/String.h"
#include "Scripting/ScriptBindingRegistry.h"

namespace NorvesLib::Core::Scripting
{
    class AngelScriptBindingRegistry final : public IScriptBindingRegistry
    {
    public:
        /// エンジンを借りて登録の出どころを記録する。エンジンはこの口より長く生存すること。
        AngelScriptBindingRegistry(asIScriptEngine& engine, const char* source);

        /// エンジンの既定の名前空間を大域へ戻す。
        ~AngelScriptBindingRegistry() override;

        AngelScriptBindingRegistry(const AngelScriptBindingRegistry&) = delete;
        AngelScriptBindingRegistry& operator=(const AngelScriptBindingRegistry&) = delete;
        AngelScriptBindingRegistry(AngelScriptBindingRegistry&&) = delete;
        AngelScriptBindingRegistry& operator=(AngelScriptBindingRegistry&&) = delete;

        asIScriptEngine* GetEngine() override;
        bool SetDefaultNamespace(const char* nameSpace) override;
        bool RegisterObjectType(const char* name, int byteSize, asDWORD flags) override;
        bool RegisterObjectProperty(const char* objectName, const char* declaration, int byteOffset) override;
        bool RegisterObjectMethod(const char* objectName, const char* declaration, const asSFuncPtr& function,
                                  asDWORD callConvention, void* auxiliary = nullptr) override;
        bool RegisterObjectBehaviour(const char* objectName, asEBehaviours behaviour, const char* declaration,
                                     const asSFuncPtr& function, asDWORD callConvention, void* auxiliary = nullptr) override;
        bool RegisterGlobalFunction(const char* declaration, const asSFuncPtr& function, asDWORD callConvention,
                                    void* auxiliary = nullptr) override;
        bool RegisterGlobalProperty(const char* declaration, void* pointer) override;
        bool RegisterEnum(const char* typeName) override;
        bool RegisterEnumValue(const char* typeName, const char* valueName, int value) override;
        bool RegisterFuncdef(const char* declaration) override;
        uint32_t GetFailureCount() const override;

    private:
        bool CheckResult(int result, const char* typeName, const char* declaration);

        asIScriptEngine& m_Engine;
        Container::AnsiString m_Source;
        uint32_t m_FailureCount = 0;
    };
} // namespace NorvesLib::Core::Scripting
