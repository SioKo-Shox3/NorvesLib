// スクリプトへ値渡しするベクトル型と、エンジンの型との変換を定義する。
#pragma once

#include "Math/Quaternion.h"
#include "Math/Transform.h"
#include "Math/Vector2.h"
#include "Math/Vector3.h"

namespace NorvesLib::Core::Scripting
{
    struct ScriptVector2
    {
        float x;
        float y;
    };

    inline ScriptVector2 MakeScriptVector2(const Math::Vector2& vector)
    {
        return ScriptVector2{vector.x, vector.y};
    }

    inline Math::Vector2 MakeMathVector2(const ScriptVector2& vector)
    {
        return Math::Vector2(vector.x, vector.y);
    }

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

    struct ScriptQuaternion
    {
        float x;
        float y;
        float z;
        float w;
    };

    inline ScriptQuaternion MakeScriptQuaternion(const Math::Quaternion& quaternion)
    {
        return ScriptQuaternion{quaternion.x, quaternion.y, quaternion.z, quaternion.w};
    }

    inline Math::Quaternion MakeMathQuaternion(const ScriptQuaternion& quaternion)
    {
        return Math::Quaternion(quaternion.x, quaternion.y, quaternion.z, quaternion.w);
    }

    struct ScriptTransform
    {
        ScriptVector3 position;
        ScriptQuaternion rotation;
        ScriptVector3 scale;
    };

    inline ScriptTransform MakeScriptTransform(const Math::Transform& transform)
    {
        return ScriptTransform{
            MakeScriptVector3(transform.position),
            MakeScriptQuaternion(transform.rotation),
            MakeScriptVector3(transform.scale)};
    }

    inline Math::Transform MakeMathTransform(const ScriptTransform& transform)
    {
        return Math::Transform(
            MakeMathVector3(transform.position),
            MakeMathQuaternion(transform.rotation),
            MakeMathVector3(transform.scale));
    }
} // namespace NorvesLib::Core::Scripting
