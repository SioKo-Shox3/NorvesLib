// AngelScript の add-on と、気象（Env 名前空間と EnvironmentRef）・時間・ログ・乱数の束縛を登録する。
// Clock の時刻指定は時計を進め、予定表が決める天候の欄への Set は false を返す。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Random/RandomStreamRegistry.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "scriptstdstring/scriptstdstring.h"
#include "scriptarray/scriptarray.h"
#include "scriptdictionary/scriptdictionary.h"
#include "scriptmath/scriptmath.h"

#include <cmath>
#include <cstdint>
#include <string>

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

        Environment::EnvironmentSystem* ResolveActiveEnvironmentSystem()
        {
            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr ? context->GetEnvironment() : nullptr;
        }

        using Environment::EEnvironmentField;

        bool IsEnvironmentEnabled(const Environment::EnvironmentSystem* system)
        {
            return system != nullptr && system->IsEnabled();
        }

        void SubmitEnvironmentTarget(Environment::EnvironmentSystem& system, Environment::EnvironmentTarget& target,
                                     float seconds)
        {
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system.SetTarget(target);
        }

        bool SetEnvironmentFieldTarget(Environment::EnvironmentSystem* system, EEnvironmentField field,
                                       float value, float seconds)
        {
            if (!IsEnvironmentEnabled(system) || !std::isfinite(value) || !std::isfinite(seconds))
            {
                return false;
            }

            const Environment::EnvironmentFieldMask mask = Environment::EnvironmentFieldBit(field);
            if ((mask & system->GetClockDrivenFields()) != 0)
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            Environment::SetEnvironmentField(target.Values, field, value);
            target.Mask = mask;
            SubmitEnvironmentTarget(*system, target, seconds);
            return true;
        }

        bool SetEnvironmentWindTarget(Environment::EnvironmentSystem* system, float directionYawDegrees,
                                      float speed, float gust, float seconds)
        {
            if (!IsEnvironmentEnabled(system) || !std::isfinite(directionYawDegrees) ||
                !std::isfinite(speed) || !std::isfinite(gust) || !std::isfinite(seconds))
            {
                return false;
            }

            constexpr Environment::EnvironmentFieldMask mask = Environment::EnvironmentFieldBit(EEnvironmentField::WindDirectionYaw) |
                Environment::EnvironmentFieldBit(EEnvironmentField::WindBaseSpeed) |
                Environment::EnvironmentFieldBit(EEnvironmentField::WindGustStrength);
            if ((mask & system->GetClockDrivenFields()) != 0)
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.WindDirectionYawDegrees = directionYawDegrees;
            target.Values.WindBaseSpeed = speed;
            target.Values.WindGustStrength = gust;
            target.Mask = mask;
            SubmitEnvironmentTarget(*system, target, seconds);
            return true;
        }

        float GetEnvironmentFieldValue(const Environment::EnvironmentSystem* system, EEnvironmentField field)
        {
            return system != nullptr ? Environment::GetEnvironmentField(system->GetState(), field) : 0.0f;
        }

        bool EnvironmentRefSetRain(float intensity, float seconds, const ScriptEnvironmentRef* reference)
        {
            return SetEnvironmentFieldTarget(ResolveEnvironmentSystem(reference), EEnvironmentField::RainIntensity,
                                             intensity, seconds);
        }

        bool EnvironmentRefSetWind(float directionYawDegrees, float speed, float gust,
                                   float seconds, const ScriptEnvironmentRef* reference)
        {
            return SetEnvironmentWindTarget(ResolveEnvironmentSystem(reference), directionYawDegrees, speed, gust, seconds);
        }

        bool EnvironmentRefSetCloudCover(float cover, float seconds, const ScriptEnvironmentRef* reference)
        {
            return SetEnvironmentFieldTarget(ResolveEnvironmentSystem(reference), EEnvironmentField::CloudCover,
                                             cover, seconds);
        }

        bool EnvironmentRefSetFogDensity(float density, float seconds, const ScriptEnvironmentRef* reference)
        {
            return SetEnvironmentFieldTarget(ResolveEnvironmentSystem(reference), EEnvironmentField::FogDensityAtBaseHeight,
                                             density, seconds);
        }

        float EnvironmentRefGetRain(const ScriptEnvironmentRef* reference)
        {
            return GetEnvironmentFieldValue(ResolveEnvironmentSystem(reference), EEnvironmentField::RainIntensity);
        }

        float EnvironmentRefGetWetness(const ScriptEnvironmentRef* reference)
        {
            return GetEnvironmentFieldValue(ResolveEnvironmentSystem(reference), EEnvironmentField::Wetness);
        }

        float EnvironmentRefGetCloudCover(const ScriptEnvironmentRef* reference)
        {
            return GetEnvironmentFieldValue(ResolveEnvironmentSystem(reference), EEnvironmentField::CloudCover);
        }

        template<EEnvironmentField Field>
        bool EnvSetField(float value, float seconds)
        {
            return SetEnvironmentFieldTarget(ResolveActiveEnvironmentSystem(), Field, value, seconds);
        }

        bool EnvSetTimeOfDay(float hours, float seconds)
        {
            Environment::EnvironmentSystem* system = ResolveActiveEnvironmentSystem();
            if (system != nullptr && system->IsClockActive())
            {
                return system->TransitionClockToHours(hours, seconds);
            }
            return SetEnvironmentFieldTarget(system, EEnvironmentField::TimeOfDayHours, hours, seconds);
        }

        bool EnvSetWind(float directionYawDegrees, float speed, float gust, float seconds)
        {
            return SetEnvironmentWindTarget(ResolveActiveEnvironmentSystem(), directionYawDegrees, speed, gust, seconds);
        }

        template<EEnvironmentField Field>
        float EnvGetField()
        {
            return GetEnvironmentFieldValue(ResolveActiveEnvironmentSystem(), Field);
        }

        bool EnvIsEnabled()
        {
            return IsEnvironmentEnabled(ResolveActiveEnvironmentSystem());
        }

        float TimeGetDeltaSeconds()
        {
            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr ? context->GetDeltaSeconds() : 0.0f;
        }

        float TimeGetFixedDeltaSeconds()
        {
            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr ? context->GetFixedDeltaSeconds() : 0.0f;
        }

        double TimeGetNowSeconds()
        {
            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr ? context->GetNowSeconds() : 0.0;
        }

        float TimeGetTimeScale()
        {
            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr ? context->GetTimeScale() : 1.0f;
        }

        template<Logging::LogLevel Level>
        void ScriptLogMessage(const std::string& message)
        {
            const auto write = []([[maybe_unused]] const char* format, [[maybe_unused]] auto... args)
            {
                if constexpr (Level == Logging::LogLevel::Info)
                {
                    NORVES_LOG_INFO("Script", format, args...);
                }
                else if constexpr (Level == Logging::LogLevel::Warning)
                {
                    NORVES_LOG_WARNING("Script", format, args...);
                }
                else if constexpr (Level == Logging::LogLevel::Error)
                {
                    NORVES_LOG_ERROR("Script", format, args...);
                }
            };

            if (asIScriptContext* context = asGetActiveContext())
            {
                int column = 0;
                const char* section = nullptr;
                const int line = context->GetLineNumber(0, &column, &section);
                if (section != nullptr && *section != '\0' && line > 0)
                {
                    write("%s:%d: %s", section, line, message.c_str());
                    return;
                }
            }
            write("%s", message.c_str());
        }

        Random::RandomStream* ResolveRandomStream(int streamId)
        {
            // AngelScript の列挙値を絞り込んでから、基底型が狭い C++ の列挙型に変換する。
            if (streamId < static_cast<int>(Random::ERandomStreamId::Gameplay) ||
                streamId > static_cast<int>(Random::ERandomStreamId::Cosmetic))
            {
                return nullptr;
            }

            const ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            Random::RandomStreamRegistry* streams = context != nullptr ? context->GetRandomStreams() : nullptr;
            return streams != nullptr ? streams->GetStream(static_cast<Random::ERandomStreamId>(streamId)) : nullptr;
        }

        uint32_t RandomNextUInt(int streamId)
        {
            Random::RandomStream* stream = ResolveRandomStream(streamId);
            return stream != nullptr ? stream->NextU32() : 0u;
        }

        float RandomNextFloat(int streamId)
        {
            Random::RandomStream* stream = ResolveRandomStream(streamId);
            return stream != nullptr ? stream->NextFloat01() : 0.0f;
        }

        float RandomRange(int streamId, float minValue, float maxValue)
        {
            Random::RandomStream* stream = ResolveRandomStream(streamId);
            return stream != nullptr ? stream->NextFloatRange(minValue, maxValue) : minValue;
        }

        uint32_t RandomBelow(int streamId, uint32_t bound)
        {
            Random::RandomStream* stream = ResolveRandomStream(streamId);
            return stream != nullptr ? stream->NextUIntBelow(bound) : 0u;
        }
    }

    // Tick などで self.GetEnvironment() から 実行環境ごとの気象を取得する。
    // 例: void Tick(EntityRef self, float dt) { EnvironmentRef env = self.GetEnvironment(); env.SetRain(0.8, 30.0); }
    // 気象の系が無効の間、Set は false を返す。
    // Clock の間、Env::SetTimeOfDay は時計を進め、予定表が決める天候の欄への Set は false を返す。
    bool RegisterScriptCoreBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        if (!RegisterScriptAddOns(registry))
        {
            return false;
        }

        const bool bRegistered =
            registry.RegisterObjectType("EnvironmentRef", sizeof(ScriptEnvironmentRef),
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
                                            asFUNCTION(EnvironmentRefGetCloudCover), asCALL_CDECL_OBJLAST) &&
            registry.SetDefaultNamespace("Env") &&
            registry.RegisterGlobalFunction("bool SetRain(float intensity, float seconds)",
                                            asFUNCTION(EnvSetField<EEnvironmentField::RainIntensity>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetWind(float directionYawDegrees, float speed, float gust, float seconds)",
                                            asFUNCTION(EnvSetWind), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetCloudCover(float cover, float seconds)",
                                            asFUNCTION(EnvSetField<EEnvironmentField::CloudCover>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetFogDensity(float density, float seconds)",
                                            asFUNCTION(EnvSetField<EEnvironmentField::FogDensityAtBaseHeight>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetTimeOfDay(float hours, float seconds)",
                                            asFUNCTION(EnvSetTimeOfDay), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetRain()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::RainIntensity>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetWetness()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::Wetness>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetCloudCover()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::CloudCover>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetFogDensity()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::FogDensityAtBaseHeight>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetTimeOfDay()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::TimeOfDayHours>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetWindDirection()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::WindDirectionYaw>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetWindSpeed()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::WindBaseSpeed>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetWindGust()",
                                            asFUNCTION(EnvGetField<EEnvironmentField::WindGustStrength>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsEnabled()",
                                            asFUNCTION(EnvIsEnabled), asCALL_CDECL) &&
            registry.SetDefaultNamespace("Time") &&
            registry.RegisterGlobalFunction("float get_dt() property",
                                            asFUNCTION(TimeGetDeltaSeconds), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float get_fixedDt() property",
                                            asFUNCTION(TimeGetFixedDeltaSeconds), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("double get_now() property",
                                            asFUNCTION(TimeGetNowSeconds), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float get_timeScale() property",
                                            asFUNCTION(TimeGetTimeScale), asCALL_CDECL) &&
            registry.SetDefaultNamespace("Log") &&
            registry.RegisterGlobalFunction("void Info(const string &in)",
                                            asFUNCTION(ScriptLogMessage<Logging::LogLevel::Info>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("void Warning(const string &in)",
                                            asFUNCTION(ScriptLogMessage<Logging::LogLevel::Warning>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("void Error(const string &in)",
                                            asFUNCTION(ScriptLogMessage<Logging::LogLevel::Error>), asCALL_CDECL) &&
            registry.SetDefaultNamespace("Random") &&
            registry.RegisterEnum("Stream") &&
            registry.RegisterEnumValue("Stream", "Gameplay", static_cast<int>(Random::ERandomStreamId::Gameplay)) &&
            registry.RegisterEnumValue("Stream", "AI", static_cast<int>(Random::ERandomStreamId::AI)) &&
            registry.RegisterEnumValue("Stream", "Cosmetic", static_cast<int>(Random::ERandomStreamId::Cosmetic)) &&
            registry.RegisterGlobalFunction("uint NextUInt(Stream)",
                                            asFUNCTION(RandomNextUInt), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float NextFloat(Stream)",
                                            asFUNCTION(RandomNextFloat), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float Range(Stream, float min, float max)",
                                            asFUNCTION(RandomRange), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("uint Below(Stream, uint bound)",
                                            asFUNCTION(RandomBelow), asCALL_CDECL);

        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting
