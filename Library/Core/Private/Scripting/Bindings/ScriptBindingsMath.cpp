// スクリプトで使う数学型を登録する。
#include "Math/QuaternionUtils.h"
#include "Math/VectorUtils.h"
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"
#include "Scripting/ScriptBindingRegistry.h"

#include <new>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        template <typename ScriptVector, auto MakeMathVector, auto MakeScriptVector>
        struct VectorOperations
        {
            static void ConstructDefault(ScriptVector* self)
            {
                new (self) ScriptVector{};
            }

            static ScriptVector Add(const ScriptVector& rhs, const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self) + MakeMathVector(rhs));
            }

            static ScriptVector Sub(const ScriptVector& rhs, const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self) - MakeMathVector(rhs));
            }

            static ScriptVector Mul(float scalar, const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self) * scalar);
            }

            static ScriptVector MulRight(float scalar, const ScriptVector* self)
            {
                return MakeScriptVector(scalar * MakeMathVector(*self));
            }

            static ScriptVector Div(float scalar, const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self) / scalar);
            }

            static ScriptVector Neg(const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self) * -1.0f);
            }

            static ScriptVector& AddAssign(const ScriptVector& rhs, ScriptVector* self)
            {
                auto vector = MakeMathVector(*self);
                vector += MakeMathVector(rhs);
                *self = MakeScriptVector(vector);
                return *self;
            }

            static ScriptVector& SubAssign(const ScriptVector& rhs, ScriptVector* self)
            {
                auto vector = MakeMathVector(*self);
                vector -= MakeMathVector(rhs);
                *self = MakeScriptVector(vector);
                return *self;
            }

            static ScriptVector& MulAssign(float scalar, ScriptVector* self)
            {
                auto vector = MakeMathVector(*self);
                vector *= scalar;
                *self = MakeScriptVector(vector);
                return *self;
            }

            static ScriptVector& DivAssign(float scalar, ScriptVector* self)
            {
                auto vector = MakeMathVector(*self);
                vector /= scalar;
                *self = MakeScriptVector(vector);
                return *self;
            }

            static bool Equals(const ScriptVector& rhs, const ScriptVector* self)
            {
                return MakeMathVector(*self) == MakeMathVector(rhs);
            }

            static float Length(const ScriptVector* self)
            {
                return MakeMathVector(*self).Length();
            }

            static float LengthSquared(const ScriptVector* self)
            {
                return MakeMathVector(*self).LengthSquared();
            }

            static ScriptVector Normalized(const ScriptVector* self)
            {
                return MakeScriptVector(MakeMathVector(*self).Normalized());
            }
        };

        using Vector2Operations = VectorOperations<ScriptVector2, MakeMathVector2, MakeScriptVector2>;
        using Vector3Operations = VectorOperations<ScriptVector3, MakeMathVector3, MakeScriptVector3>;

        void ConstructVector2(float x, float y, ScriptVector2* self)
        {
            new (self) ScriptVector2{x, y};
        }

        void ConstructVector3(float x, float y, float z, ScriptVector3* self)
        {
            new (self) ScriptVector3{x, y, z};
        }

        void ConstructDefaultQuaternion(ScriptQuaternion* self)
        {
            new (self) ScriptQuaternion(MakeScriptQuaternion(Math::Quaternion::Identity));
        }

        void ConstructQuaternion(float x, float y, float z, float w, ScriptQuaternion* self)
        {
            new (self) ScriptQuaternion{x, y, z, w};
        }

        ScriptQuaternion QuaternionMul(const ScriptQuaternion& rhs, const ScriptQuaternion* self)
        {
            return MakeScriptQuaternion(MakeMathQuaternion(*self) * MakeMathQuaternion(rhs));
        }

        ScriptVector3 QuaternionRotateVector(const ScriptVector3& vector, const ScriptQuaternion* self)
        {
            return MakeScriptVector3(MakeMathQuaternion(*self) * MakeMathVector3(vector));
        }

        bool QuaternionEquals(const ScriptQuaternion& rhs, const ScriptQuaternion* self)
        {
            return MakeMathQuaternion(*self) == MakeMathQuaternion(rhs);
        }

        ScriptQuaternion QuaternionNormalized(const ScriptQuaternion* self)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::Normalize(MakeMathQuaternion(*self)));
        }

        ScriptQuaternion QuaternionInverse(const ScriptQuaternion* self)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::Inverse(MakeMathQuaternion(*self)));
        }

        ScriptQuaternion QuaternionConjugate(const ScriptQuaternion* self)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::Conjugate(MakeMathQuaternion(*self)));
        }

        /// オイラー角をラジアンで返す。
        ScriptVector3 QuaternionToEuler(const ScriptQuaternion* self)
        {
            return MakeScriptVector3(Math::QuaternionUtils::ToEulerAngles(MakeMathQuaternion(*self)));
        }

        void ConstructDefaultTransform(ScriptTransform* self)
        {
            new (self) ScriptTransform(MakeScriptTransform(Math::Transform::Identity));
        }

        void ConstructTransform(const ScriptVector3& position, const ScriptQuaternion& rotation,
                                const ScriptVector3& scale, ScriptTransform* self)
        {
            new (self) ScriptTransform{position, rotation, scale};
        }

        ScriptTransform TransformMul(const ScriptTransform& rhs, const ScriptTransform* self)
        {
            return MakeScriptTransform(MakeMathTransform(*self) * MakeMathTransform(rhs));
        }

        ScriptVector3 TransformPoint(const ScriptVector3& point, const ScriptTransform* self)
        {
            return MakeScriptVector3(MakeMathTransform(*self).TransformPoint(MakeMathVector3(point)));
        }

        ScriptVector3 TransformDirection(const ScriptVector3& direction, const ScriptTransform* self)
        {
            return MakeScriptVector3(MakeMathTransform(*self).TransformDirection(MakeMathVector3(direction)));
        }

        ScriptVector3 TransformVector(const ScriptVector3& vector, const ScriptTransform* self)
        {
            return MakeScriptVector3(MakeMathTransform(*self).TransformVector(MakeMathVector3(vector)));
        }

        ScriptTransform TransformInverse(const ScriptTransform* self)
        {
            return MakeScriptTransform(MakeMathTransform(*self).Inverse());
        }

        float Vector3Dot(const ScriptVector3& a, const ScriptVector3& b)
        {
            return Math::VectorUtils::Dot(MakeMathVector3(a), MakeMathVector3(b));
        }

        ScriptVector3 Vector3Cross(const ScriptVector3& a, const ScriptVector3& b)
        {
            return MakeScriptVector3(Math::VectorUtils::Cross(MakeMathVector3(a), MakeMathVector3(b)));
        }

        float Vector3Distance(const ScriptVector3& a, const ScriptVector3& b)
        {
            return Math::VectorUtils::Distance(MakeMathVector3(a), MakeMathVector3(b));
        }

        ScriptVector3 Vector3Lerp(const ScriptVector3& a, const ScriptVector3& b, float t)
        {
            return MakeScriptVector3(Math::VectorUtils::Lerp(MakeMathVector3(a), MakeMathVector3(b), t));
        }

        ScriptQuaternion QuaternionSlerp(const ScriptQuaternion& a, const ScriptQuaternion& b, float t)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::Slerp(MakeMathQuaternion(a), MakeMathQuaternion(b), t));
        }

        ScriptQuaternion QuaternionLerp(const ScriptQuaternion& a, const ScriptQuaternion& b, float t)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::Lerp(MakeMathQuaternion(a), MakeMathQuaternion(b), t));
        }

        ScriptQuaternion QuaternionLookRotation(const ScriptVector3& forward)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::LookRotation(MakeMathVector3(forward), Math::Vector3::Up));
        }

        ScriptQuaternion QuaternionLookRotationWithUp(const ScriptVector3& forward, const ScriptVector3& up)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::LookRotation(MakeMathVector3(forward), MakeMathVector3(up)));
        }

        /// 軸周りの角度をラジアンで受け取る。
        ScriptQuaternion QuaternionFromAxisAngle(const ScriptVector3& axis, float angleRadians)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::FromAxisAngle(MakeMathVector3(axis), angleRadians));
        }

        /// オイラー角をラジアンで受け取る。
        ScriptQuaternion QuaternionFromEuler(const ScriptVector3& angles)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::FromEulerAngles(MakeMathVector3(angles)));
        }

        ScriptQuaternion QuaternionFromToRotation(const ScriptVector3& from, const ScriptVector3& to)
        {
            return MakeScriptQuaternion(Math::QuaternionUtils::FromToRotation(MakeMathVector3(from), MakeMathVector3(to)));
        }

        float QuaternionDot(const ScriptQuaternion& a, const ScriptQuaternion& b)
        {
            return Math::QuaternionUtils::Dot(MakeMathQuaternion(a), MakeMathQuaternion(b));
        }

        /// 回転間の角度をラジアンで返す。
        float QuaternionAngle(const ScriptQuaternion& a, const ScriptQuaternion& b)
        {
            return Math::QuaternionUtils::Angle(MakeMathQuaternion(a), MakeMathQuaternion(b));
        }

        /// 最大回転量を度として受け取り、エンジンの関数へそのまま渡す。
        ScriptQuaternion QuaternionRotateTowards(const ScriptQuaternion& from, const ScriptQuaternion& to,
                                                  float maxDegreesDelta)
        {
            return MakeScriptQuaternion(
                Math::QuaternionUtils::RotateTowards(MakeMathQuaternion(from), MakeMathQuaternion(to), maxDegreesDelta));
        }

        bool RegisterVector2(IScriptBindingRegistry& registry)
        {
            return registry.RegisterObjectType("Vector2", sizeof(ScriptVector2),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptVector2>()) &&
                   registry.RegisterObjectProperty("Vector2", "float x", asOFFSET(ScriptVector2, x)) &&
                   registry.RegisterObjectProperty("Vector2", "float y", asOFFSET(ScriptVector2, y)) &&
                   registry.RegisterObjectBehaviour("Vector2", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(Vector2Operations::ConstructDefault), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectBehaviour("Vector2", asBEHAVE_CONSTRUCT, "void f(float, float)",
                                                    asFUNCTION(ConstructVector2), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opAdd(const Vector2 &in) const",
                                                  asFUNCTION(Vector2Operations::Add), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opSub(const Vector2 &in) const",
                                                  asFUNCTION(Vector2Operations::Sub), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opMul(float) const",
                                                  asFUNCTION(Vector2Operations::Mul), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opMul_r(float) const",
                                                  asFUNCTION(Vector2Operations::MulRight), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opDiv(float) const",
                                                  asFUNCTION(Vector2Operations::Div), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 opNeg() const",
                                                  asFUNCTION(Vector2Operations::Neg), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 &opAddAssign(const Vector2 &in)",
                                                  asFUNCTION(Vector2Operations::AddAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 &opSubAssign(const Vector2 &in)",
                                                  asFUNCTION(Vector2Operations::SubAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 &opMulAssign(float)",
                                                  asFUNCTION(Vector2Operations::MulAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 &opDivAssign(float)",
                                                  asFUNCTION(Vector2Operations::DivAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "bool opEquals(const Vector2 &in) const",
                                                  asFUNCTION(Vector2Operations::Equals), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "float Length() const",
                                                  asFUNCTION(Vector2Operations::Length), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector2", "Vector2 Normalized() const",
                                                  asFUNCTION(Vector2Operations::Normalized), asCALL_CDECL_OBJLAST);
        }

        bool RegisterVector3(IScriptBindingRegistry& registry)
        {
            return registry.RegisterObjectType("Vector3", sizeof(ScriptVector3),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptVector3>()) &&
                   registry.RegisterObjectProperty("Vector3", "float x", asOFFSET(ScriptVector3, x)) &&
                   registry.RegisterObjectProperty("Vector3", "float y", asOFFSET(ScriptVector3, y)) &&
                   registry.RegisterObjectProperty("Vector3", "float z", asOFFSET(ScriptVector3, z)) &&
                   registry.RegisterObjectBehaviour("Vector3", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(Vector3Operations::ConstructDefault), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectBehaviour("Vector3", asBEHAVE_CONSTRUCT, "void f(float, float, float)",
                                                    asFUNCTION(ConstructVector3), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opAdd(const Vector3 &in) const",
                                                  asFUNCTION(Vector3Operations::Add), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opSub(const Vector3 &in) const",
                                                  asFUNCTION(Vector3Operations::Sub), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opMul(float) const",
                                                  asFUNCTION(Vector3Operations::Mul), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opMul_r(float) const",
                                                  asFUNCTION(Vector3Operations::MulRight), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opDiv(float) const",
                                                  asFUNCTION(Vector3Operations::Div), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 opNeg() const",
                                                  asFUNCTION(Vector3Operations::Neg), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 &opAddAssign(const Vector3 &in)",
                                                  asFUNCTION(Vector3Operations::AddAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 &opSubAssign(const Vector3 &in)",
                                                  asFUNCTION(Vector3Operations::SubAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 &opMulAssign(float)",
                                                  asFUNCTION(Vector3Operations::MulAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 &opDivAssign(float)",
                                                  asFUNCTION(Vector3Operations::DivAssign), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "bool opEquals(const Vector3 &in) const",
                                                  asFUNCTION(Vector3Operations::Equals), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "float Length() const",
                                                  asFUNCTION(Vector3Operations::Length), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "float LengthSquared() const",
                                                  asFUNCTION(Vector3Operations::LengthSquared), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Vector3", "Vector3 Normalized() const",
                                                  asFUNCTION(Vector3Operations::Normalized), asCALL_CDECL_OBJLAST);
        }

        bool RegisterQuaternion(IScriptBindingRegistry& registry)
        {
            return registry.RegisterObjectType("Quaternion", sizeof(ScriptQuaternion),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptQuaternion>()) &&
                   registry.RegisterObjectProperty("Quaternion", "float x", asOFFSET(ScriptQuaternion, x)) &&
                   registry.RegisterObjectProperty("Quaternion", "float y", asOFFSET(ScriptQuaternion, y)) &&
                   registry.RegisterObjectProperty("Quaternion", "float z", asOFFSET(ScriptQuaternion, z)) &&
                   registry.RegisterObjectProperty("Quaternion", "float w", asOFFSET(ScriptQuaternion, w)) &&
                   registry.RegisterObjectBehaviour("Quaternion", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(ConstructDefaultQuaternion), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectBehaviour("Quaternion", asBEHAVE_CONSTRUCT, "void f(float, float, float, float)",
                                                    asFUNCTION(ConstructQuaternion), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Quaternion opMul(const Quaternion &in) const",
                                                  asFUNCTION(QuaternionMul), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Vector3 opMul(const Vector3 &in) const",
                                                  asFUNCTION(QuaternionRotateVector), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "bool opEquals(const Quaternion &in) const",
                                                  asFUNCTION(QuaternionEquals), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Quaternion Normalized() const",
                                                  asFUNCTION(QuaternionNormalized), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Quaternion Inverse() const",
                                                  asFUNCTION(QuaternionInverse), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Quaternion Conjugate() const",
                                                  asFUNCTION(QuaternionConjugate), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Quaternion", "Vector3 ToEuler() const",
                                                  asFUNCTION(QuaternionToEuler), asCALL_CDECL_OBJLAST);
        }

        bool RegisterTransform(IScriptBindingRegistry& registry)
        {
            return registry.RegisterObjectType("Transform", sizeof(ScriptTransform),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptTransform>()) &&
                   registry.RegisterObjectProperty("Transform", "Vector3 position", asOFFSET(ScriptTransform, position)) &&
                   registry.RegisterObjectProperty("Transform", "Quaternion rotation", asOFFSET(ScriptTransform, rotation)) &&
                   registry.RegisterObjectProperty("Transform", "Vector3 scale", asOFFSET(ScriptTransform, scale)) &&
                   registry.RegisterObjectBehaviour("Transform", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(ConstructDefaultTransform), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectBehaviour("Transform", asBEHAVE_CONSTRUCT,
                                                    "void f(const Vector3 &in, const Quaternion &in, const Vector3 &in)",
                                                    asFUNCTION(ConstructTransform), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Transform", "Transform opMul(const Transform &in) const",
                                                  asFUNCTION(TransformMul), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Transform", "Vector3 TransformPoint(const Vector3 &in) const",
                                                  asFUNCTION(TransformPoint), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Transform", "Vector3 TransformDirection(const Vector3 &in) const",
                                                  asFUNCTION(TransformDirection), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Transform", "Vector3 TransformVector(const Vector3 &in) const",
                                                  asFUNCTION(TransformVector), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectMethod("Transform", "Transform Inverse() const",
                                                  asFUNCTION(TransformInverse), asCALL_CDECL_OBJLAST);
        }

        bool RegisterMathFunctions(IScriptBindingRegistry& registry)
        {
            return registry.RegisterGlobalFunction("float Dot(const Vector3 &in, const Vector3 &in)",
                                                   asFUNCTION(Vector3Dot), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Vector3 Cross(const Vector3 &in, const Vector3 &in)",
                                                   asFUNCTION(Vector3Cross), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("float Distance(const Vector3 &in, const Vector3 &in)",
                                                   asFUNCTION(Vector3Distance), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Vector3 Lerp(const Vector3 &in, const Vector3 &in, float)",
                                                   asFUNCTION(Vector3Lerp), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion Slerp(const Quaternion &in, const Quaternion &in, float)",
                                                   asFUNCTION(QuaternionSlerp), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion Lerp(const Quaternion &in, const Quaternion &in, float)",
                                                   asFUNCTION(QuaternionLerp), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion LookRotation(const Vector3 &in)",
                                                   asFUNCTION(QuaternionLookRotation), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion LookRotation(const Vector3 &in, const Vector3 &in)",
                                                   asFUNCTION(QuaternionLookRotationWithUp), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion FromAxisAngle(const Vector3 &in, float)",
                                                   asFUNCTION(QuaternionFromAxisAngle), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion FromEuler(const Vector3 &in)",
                                                   asFUNCTION(QuaternionFromEuler), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion FromToRotation(const Vector3 &in, const Vector3 &in)",
                                                   asFUNCTION(QuaternionFromToRotation), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("float Dot(const Quaternion &in, const Quaternion &in)",
                                                   asFUNCTION(QuaternionDot), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("float Angle(const Quaternion &in, const Quaternion &in)",
                                                   asFUNCTION(QuaternionAngle), asCALL_CDECL) &&
                   registry.RegisterGlobalFunction("Quaternion RotateTowards(const Quaternion &in, const Quaternion &in, float)",
                                                   asFUNCTION(QuaternionRotateTowards), asCALL_CDECL);
        }
    }

    bool RegisterScriptMathBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        if (!registry.SetDefaultNamespace("") ||
            !RegisterVector2(registry) ||
            !RegisterVector3(registry) ||
            !RegisterQuaternion(registry) ||
            !RegisterTransform(registry) ||
            !registry.SetDefaultNamespace("Math"))
        {
            return false;
        }

        const bool bRegistered = RegisterMathFunctions(registry);
        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting
