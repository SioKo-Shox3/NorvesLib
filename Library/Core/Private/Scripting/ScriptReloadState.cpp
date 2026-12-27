// リロード時に名前と型が一致するメンバの値を新しいスクリプトオブジェクトへコピーする。
#include "Scripting/ScriptReloadState.h"

#include "Scripting/Bindings/ScriptMathTypes.h"

#include <cstring>
#include <string>

namespace NorvesLib::Core::Scripting
{
    ScriptReloadStateResult CopyMatchingScriptState(asIScriptObject& previous, asIScriptObject& next)
    {
        ScriptReloadStateResult result;
        if (&previous == &next)
        {
            return result;
        }

        asIScriptEngine* engine = next.GetEngine();
        if (engine == nullptr)
        {
            return result;
        }

        const int stringTypeId = engine->GetTypeIdByDecl("string");
        const int vector3TypeId = engine->GetTypeIdByDecl("Vector3");
        const int quaternionTypeId = engine->GetTypeIdByDecl("Quaternion");
        const asUINT previousCount = previous.GetPropertyCount();
        const asUINT nextCount = next.GetPropertyCount();
        for (asUINT i = 0; i < nextCount; ++i)
        {
            // 新しい側が対象の型のときだけ、同名のメンバとの型の違いを数える。
            const int typeId = next.GetPropertyTypeId(i);
            if (typeId < 0 || (typeId & asTYPEID_OBJHANDLE) != 0)
            {
                continue;
            }
            if (typeId != asTYPEID_FLOAT && typeId != asTYPEID_INT32 && typeId != asTYPEID_BOOL &&
                typeId != stringTypeId && typeId != vector3TypeId && typeId != quaternionTypeId)
            {
                continue;
            }

            const char* name = next.GetPropertyName(i);
            if (name == nullptr)
            {
                continue;
            }

            asUINT previousIndex = 0;
            for (; previousIndex < previousCount; ++previousIndex)
            {
                const char* previousName = previous.GetPropertyName(previousIndex);
                if (previousName != nullptr && std::strcmp(previousName, name) == 0)
                {
                    break;
                }
            }
            if (previousIndex == previousCount)
            {
                continue;
            }
            if (previous.GetPropertyTypeId(previousIndex) != typeId)
            {
                ++result.TypeMismatchCount;
                continue;
            }

            const void* src = previous.GetAddressOfProperty(previousIndex);
            void* dst = next.GetAddressOfProperty(i);
            if (src == nullptr || dst == nullptr)
            {
                continue;
            }

            if (typeId == asTYPEID_FLOAT)
            {
                std::memcpy(dst, src, sizeof(float));
            }
            else if (typeId == asTYPEID_INT32)
            {
                std::memcpy(dst, src, sizeof(int32_t));
            }
            else if (typeId == asTYPEID_BOOL)
            {
                std::memcpy(dst, src, sizeof(bool));
            }
            else if (typeId == stringTypeId)
            {
                *static_cast<std::string*>(dst) = *static_cast<const std::string*>(src);
            }
            else if (typeId == vector3TypeId)
            {
                *static_cast<ScriptVector3*>(dst) = *static_cast<const ScriptVector3*>(src);
            }
            else if (typeId == quaternionTypeId)
            {
                *static_cast<ScriptQuaternion*>(dst) = *static_cast<const ScriptQuaternion*>(src);
            }
            ++result.CopiedCount;
        }
        return result;
    }
} // 名前空間 NorvesLib::Core::Scripting
