// クエリのスクリプト API を登録する入口を定義する。
#include "Scripting/Bindings/ScriptBindingContext.h"

namespace NorvesLib::Core::Scripting
{
    bool RegisterScriptQueryBindings(IScriptBindingRegistry&, ScriptBindingContext&)
    {
        // 後でクエリの API を登録する。
        return true;
    }
} // namespace NorvesLib::Core::Scripting
