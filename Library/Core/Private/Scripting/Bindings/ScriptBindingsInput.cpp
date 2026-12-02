// 入力のスクリプト API を登録する入口を定義する。
#include "Scripting/Bindings/ScriptBindingContext.h"

namespace NorvesLib::Core::Scripting
{
    bool RegisterScriptInputBindings(IScriptBindingRegistry&, ScriptBindingContext&)
    {
        // 後で入力の API を登録する。
        return true;
    }
} // namespace NorvesLib::Core::Scripting
