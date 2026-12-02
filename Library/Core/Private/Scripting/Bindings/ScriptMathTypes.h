// スクリプトへ値渡しするベクトル型と、エンジンの型との変換を定義する。
#pragma once

#include "Math/Vector3.h"

namespace NorvesLib::Core::Scripting
{
    struct ScriptVector3
    {
        float x;
        float y;
        float z;
    };

    inline ScriptVector3 MakeScriptVector3(const Math::Vector3& vector)
    {
        return ScriptVector3{vector.x, vector.y, vector.z};
    }

    inline Math::Vector3 MakeMathVector3(const ScriptVector3& vector)
    {
        return Math::Vector3(vector.x, vector.y, vector.z);
    }
} // namespace NorvesLib::Core::Scripting
