// AngelScript の add-on と、スクリプトから気象を操作する EnvironmentRef の束縛を登録する。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "scriptstdstring/scriptstdstring.h"
#include "scriptarray/scriptarray.h"
#include "scriptdictionary/scriptdictionary.h"
#include "scriptmath/scriptmath.h"

#include <cmath>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        /// 公式 add-on を依存順に大域へ登録し、主要な宣言が登録されたことを確かめる。
        bool RegisterScriptAddOns(IScriptBindingRegistry& registry)
        {
            asIScriptEngine* engine = registry.GetEngine();
            if (engine == nullptr)
            {
                NORVES_LOG_ERROR("Scripting", "AngelScript の add-on の登録に必要なエンジンを取得できません");
                return false;
            }
            if (!registry.SetDefaultNamespace(""))
            {
                return false;
            }

            RegisterStdString(engine);
            RegisterScriptArray(engine, true);
            RegisterStdStringUtils(engine);
            RegisterScriptDictionary(engine);
            RegisterScriptMath(engine);

            const char* missingAddOn = nullptr;
            if (engine->GetTypeInfoByName("string") == nullptr)
            {
                missingAddOn = "scriptstdstring";
            }
            else if (engine->GetTypeInfoByName("array") == nullptr)
            {
                missingAddOn = "scriptarray";
            }
            else if (engine->GetTypeInfoByName("dictionary") == nullptr)
            {
                missingAddOn = "scriptdictionary";
            }
            else if (engine->GetGlobalFunctionByDecl("float sqrt(float)") == nullptr)
            {
                missingAddOn = "scriptmath";
            }

            if (missingAddOn != nullptr)
            {
                NORVES_LOG_ERROR("Scripting", "AngelScript の add-on を登録できません: %s", missingAddOn);
                return false;
            }
            return true;
        }

        Environment::EnvironmentSystem* ResolveEnvironmentSystem(const ScriptEnvironmentRef* reference)
        {
            if (reference == nullptr)
            {
                return nullptr;
            }

            ScriptBindingContext* context = ScriptBindingContext::FromPointer(reference->Context);
            return context != nullptr ? context->GetEnvironment() : nullptr;
        }

        bool EnvironmentRefSetRain(float intensity, float seconds, const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(intensity) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.RainIntensity = intensity;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::RainIntensity);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        bool EnvironmentRefSetWind(float directionYawDegrees, float baseSpeed, float gustStrength,
                                          float seconds, const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(directionYawDegrees) ||
                !std::isfinite(baseSpeed) || !std::isfinite(gustStrength) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.WindDirectionYawDegrees = directionYawDegrees;
            target.Values.WindBaseSpeed = baseSpeed;
            target.Values.WindGustStrength = gustStrength;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindDirectionYaw) |
                          Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindBaseSpeed) |
                          Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindGustStrength);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        bool EnvironmentRefSetCloudCover(float cover, float seconds, const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(cover) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.CloudCover = cover;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::CloudCover);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        bool EnvironmentRefSetFogDensity(float density, float seconds, const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(density) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.FogDensityAtBaseHeight = density;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::FogDensityAtBaseHeight);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        float EnvironmentRefGetRain(const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().RainIntensity : 0.0f;
        }

        float EnvironmentRefGetWetness(const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().Wetness : 0.0f;
        }

        float EnvironmentRefGetCloudCover(const ScriptEnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().CloudCover : 0.0f;
        }
    }

    // Tick などで self.GetEnvironment() から 実行環境ごとの気象を取得する。
    // 例: void Tick(EntityRef self, float dt) { EnvironmentRef env = self.GetEnvironment(); env.SetRain(0.8, 30.0); }
    // 気象の系が無効の間、Set は false を返す。
    bool RegisterScriptCoreBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        if (!RegisterScriptAddOns(registry))
        {
            return false;
        }

        return registry.RegisterObjectType("EnvironmentRef", sizeof(ScriptEnvironmentRef),
                                           asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptEnvironmentRef>()) &&
               registry.RegisterObjectMethod("EnvironmentRef", "bool SetRain(float, float)",
                                             asFUNCTION(EnvironmentRefSetRain), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "bool SetWind(float, float, float, float)",
                                             asFUNCTION(EnvironmentRefSetWind), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "bool SetCloudCover(float, float)",
                                             asFUNCTION(EnvironmentRefSetCloudCover), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "bool SetFogDensity(float, float)",
                                             asFUNCTION(EnvironmentRefSetFogDensity), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "float GetRain() const",
                                             asFUNCTION(EnvironmentRefGetRain), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "float GetWetness() const",
                                             asFUNCTION(EnvironmentRefGetWetness), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EnvironmentRef", "float GetCloudCover() const",
                                             asFUNCTION(EnvironmentRefGetCloudCover), asCALL_CDECL_OBJLAST);
    }
} // namespace NorvesLib::Core::Scripting
