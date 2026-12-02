// スクリプトで使う数学型を登録する。
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"
#include "Scripting/ScriptBindingRegistry.h"

namespace NorvesLib::Core::Scripting
{
    bool RegisterScriptMathBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        return registry.RegisterObjectType("Vector3", sizeof(ScriptVector3),
                                           asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptVector3>()) &&
               registry.RegisterObjectProperty("Vector3", "float x", asOFFSET(ScriptVector3, x)) &&
               registry.RegisterObjectProperty("Vector3", "float y", asOFFSET(ScriptVector3, y)) &&
               registry.RegisterObjectProperty("Vector3", "float z", asOFFSET(ScriptVector3, z));
    }
} // namespace NorvesLib::Core::Scripting
