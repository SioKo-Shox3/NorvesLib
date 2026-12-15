// 動物の設定を JSON から読み、同じ行動を使うアーキタイプで定義を共有する。
#include "AI/Behavior/AnimalArchetype.h"

#include "AI/Behavior/BehaviorJson.h"
#include "AI/Motor/AnimalMotor.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Asset/AssetFileReader.h"
#include "Asset/AssetPath.h"
#include "Locomotion/QuadrupedLocomotionJson.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::AI
{
    using Core::Container::AnsiStringView;
    using Core::Container::MakeShared;
    using Core::Container::String;
    using Core::Container::TSharedPtr;
    using Core::JsonValue;

    void BrainSteeringAccess::ClearFlockOverride(SteeringAgentComponent& agent)
    {
        agent.ClearFlockOverride();
    }

    void BrainSteeringAccess::SetMotorParams(SteeringAgentComponent& agent,
                                            const Core::Locomotion::QuadrupedLocomotionParams& params)
    {
        agent.GetOrCreateMotor().SetParams(params);
    }

    namespace
    {
        using namespace BehaviorJson;
        constexpr float MinPositive = std::numeric_limits<float>::denorm_min();

        bool ReadLogicalPath(JsonValue object, const char* key, const String& path, String& out,
                             bool required, String& error)
        {
            if (!ReadString(object, key, path, out, required, false, error))
            {
                return false;
            }
            if (out.empty())
            {
                return true;
            }
            if (out.find('\0') != String::npos)
            {
                return Fail(error, Join(path, key), "にヌル文字は使えません");
            }
            const auto normalized = Core::Asset::AssetPath::Normalize(AnsiStringView(out));
            if (!normalized.HasLogicalPath() || normalized.GetLogicalPath() != out)
            {
                return Fail(error, Join(path, key), "には Assets/ を除いた正規化済みの論理パスを指定してください");
            }
            return true;
        }

        bool ReadBody(JsonValue body, AnimalBodyParams& out, String& error)
        {
            return CheckKeys(body, "body", {"radius", "height"}, error) &&
                   ReadFloat(body, "radius", "body", out.Radius, false, MinPositive, 10.0f, error) &&
                   ReadFloat(body, "height", "body", out.Height, false, MinPositive, 10.0f, error);
        }

        bool ReadMotion(JsonValue motion, AnimalMotionParams& out, String& error)
        {
            return CheckKeys(motion, "motion", {"locomotion", "strideScale"}, error) &&
                   ReadLogicalPath(motion, "locomotion", "motion", out.LocomotionProfile, false, error) &&
                   ReadFloat(motion, "strideScale", "motion", out.StrideScale, false, MinPositive, 4.0f, error);
        }

        bool ReadFlock(JsonValue flock, Steering::FlockSettings& out, String& error)
        {
            const String path = "steering.flock";
            return CheckKeys(flock, path, {"separation", "alignment", "cohesion", "radius", "heightBand"}, error) &&
                   ReadFloat(flock, "separation", path, out.SeparationWeight, false, 0.0f, 10.0f, error) &&
                   ReadFloat(flock, "alignment", path, out.AlignmentWeight, false, 0.0f, 10.0f, error) &&
                   ReadFloat(flock, "cohesion", path, out.CohesionWeight, false, 0.0f, 10.0f, error) &&
                   ReadFloat(flock, "radius", path, out.Radius, false, 0.0f, 100.0f, error) &&
                   ReadFloat(flock, "heightBand", path, out.HeightBand, false, 0.0f, 100.0f, error);
        }

        bool ReadSteering(JsonValue steering, AnimalSteeringParams& out, String& error)
        {
            if (!CheckKeys(steering, "steering", {"maxSpeed", "maxAcceleration", "turnRateBySpeed", "navProfile", "flock"}, error) ||
                !ReadFloat(steering, "maxSpeed", "steering", out.MaxSpeed, false, MinPositive, 50.0f, error) ||
                !ReadFloat(steering, "maxAcceleration", "steering", out.MaxAcceleration, false, MinPositive, 200.0f, error) ||
                !ReadName(steering, "navProfile", "steering", out.NavProfile, false, error))
            {
                return false;
            }
            out.bHasMaxSpeed = steering.HasMember("maxSpeed");
            out.bHasMaxAcceleration = steering.HasMember("maxAcceleration");
            out.bHasTurnRate = steering.HasMember("turnRateBySpeed");
            if (out.bHasTurnRate)
            {
                float rates[4];
                if (!ReadFloatArray(steering, "turnRateBySpeed", "steering", rates, 4, true, MinPositive, 50.0f, error))
                {
                    return false;
                }
                out.TurnRateBySpeed = Math::Vector4(rates[0], rates[1], rates[2], rates[3]);
            }
            out.bHasFlock = steering.HasMember("flock");
            return !out.bHasFlock || ReadFlock(steering.FindMember("flock"), out.Flock, error);
        }

        bool ReadSenses(JsonValue senses, AnimalSenseParams& out, String& error)
        {
            const auto read = [&](const char* key, bool& present, float& value, float minValue, float maxValue)
            {
                present = senses.HasMember(key);
                return ReadFloat(senses, key, "senses", value, false, minValue, maxValue, error);
            };
            return CheckKeys(senses, "senses", {"eyeHeight", "fieldOfViewDegrees", "vision", "hearing",
                                                 "smell", "updateHz"}, error) &&
                   read("eyeHeight", out.bHasEyeHeight, out.EyeHeight, 0.0f, 10.0f) &&
                   read("fieldOfViewDegrees", out.bHasFieldOfView, out.FieldOfViewDegrees, MinPositive, 360.0f) &&
                   read("vision", out.bHasVision, out.Vision, 0.0f, 10.0f) &&
                   read("hearing", out.bHasHearing, out.Hearing, 0.0f, 10.0f) &&
                   read("smell", out.bHasSmell, out.Smell, 0.0f, 10.0f) &&
                   read("updateHz", out.bHasUpdateHz, out.UpdateHz, MinPositive, 60.0f);
        }

        bool ReadExpression(JsonValue expression, AnimalArchetype& out, String& error)
        {
            if (!CheckKeys(expression, "expression", {"lookPriority", "stances"}, error) ||
                !ReadInt(expression, "lookPriority", "expression", out.LookPriority, false, 0, 1000, error))
            {
                return false;
            }
            const auto stances = expression.FindMember("stances");
            return !stances.IsValid() || ParseStancesJson(stances, "expression.stances", out.Stances, error);
        }

        bool ReadBehavior(JsonValue behavior, AnimalArchetype& out, String& error)
        {
            String subject;
            if (!CheckKeys(behavior, "behavior", {"machine", "affinitySubject"}, error) ||
                !ReadLogicalPath(behavior, "machine", "behavior", out.BehaviorPath, true, error) ||
                !ReadName(behavior, "affinitySubject", "behavior", subject, false, error))
            {
                return false;
            }
            out.AffinitySubject = Core::Identity(subject);
            return true;
        }
    } // namespace

    bool ParseAnimalArchetypeJson(Core::Container::Span<const uint8_t> json, AnimalArchetype& out, String& error)
    {
        using namespace BehaviorJson;
        Core::JsonDocument document;
        if (!ParseDocument(json, document, error))
        {
            return false;
        }
        const auto root = document.GetRoot();
        String schema;
        if (!CheckKeys(root, "", {"schema", "name", "body", "motion", "steering", "senses",
                                  "affinity", "expression", "behavior"}, error) ||
            !ReadString(root, "schema", "", schema, true, false, error))
        {
            return false;
        }
        if (schema != "ai.animal-archetype.v1")
        {
            return Fail(error, "schema", "には ai.animal-archetype.v1 を指定してください");
        }

        AnimalArchetype parsed;
        if (!ReadName(root, "name", "", parsed.Name, true, error) ||
            (root.HasMember("body") && !ReadBody(root.FindMember("body"), parsed.Body, error)) ||
            (root.HasMember("motion") && !ReadMotion(root.FindMember("motion"), parsed.Motion, error)) ||
            (root.HasMember("steering") && !ReadSteering(root.FindMember("steering"), parsed.Steering, error)) ||
            (root.HasMember("senses") && !ReadSenses(root.FindMember("senses"), parsed.Senses, error)) ||
            !ParseAffinityJson(root.FindMember("affinity"), "affinity", parsed.Affinity, parsed.AffinityMap, error) ||
            (root.HasMember("expression") && !ReadExpression(root.FindMember("expression"), parsed, error)) ||
            !ReadBehavior(root.FindMember("behavior"), parsed, error))
        {
            return false;
        }
        out = std::move(parsed);
        return true;
    }

    namespace
    {
        const char* ReadFailure(Core::Asset::AssetReadStatus status)
        {
            return status == Core::Asset::AssetReadStatus::FileNotFound
                ? "ファイルが見つかりません" : "ファイルを読み込めません";
        }

        template<typename T, typename Parser>
        bool ReadJsonFile(const String& path, T& out, Parser parse, String& error)
        {
            const auto asset = Core::Asset::AssetFileReader().Read(path);
            if (!asset.Succeeded())
            {
                return BehaviorJson::Fail(error, "$", ReadFailure(asset.Status));
            }
            return parse(asset.Blob.GetSpan(), out, error);
        }
    } // namespace

    void AnimalArchetypeCache::BehaviorEntry::Read()
    {
        auto parsed = MakeShared<BehaviorMachineDefinition>();
        if (ReadJsonFile(Path, *parsed, ParseBehaviorMachineJson, Error))
        {
            Definition = std::move(parsed);
            Error.clear();
        }
    }

    const AnimalArchetypeCache::BehaviorEntry& AnimalArchetypeCache::FindBehavior(const String& path)
    {
        for (const auto& entry : m_Behaviors)
        {
            if (entry.Path == path)
            {
                return entry;
            }
        }
        auto& entry = m_Behaviors.emplace_back();
        entry.Path = path;
        entry.Read();
        return entry;
    }

    const AnimalArchetypeCache::Entry* AnimalArchetypeCache::FindEntry(AnsiStringView name) const
    {
        for (const auto& entry : m_Entries)
        {
            if (name.empty() ? entry.Name.empty() : AnsiStringView(entry.Name) == name)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    TSharedPtr<const AnimalArchetype> AnimalArchetypeCache::Find(AnsiStringView name)
    {
        if (const auto* entry = FindEntry(name))
        {
            if (!entry->Archetype)
            {
                m_LastError = entry->Error;
            }
            return entry->Archetype;
        }
        auto& entry = m_Entries.emplace_back();
        entry.Name = String(name);
        Load(entry);
        return entry.Archetype;
    }

    // 成功時は空文字列、失敗時は読み込めなかったファイルの論理パスを返す。
    String AnimalArchetypeCache::Load(Entry& entry)
    {
        const auto fail = [&](const String& path, const String& reason)
        {
            entry.Error = path + ": " + reason;
            m_LastError = entry.Error;
            NORVES_LOG_WARNING("AI", "動物のアーキタイプ %s を読み込めません。%s", entry.Name.c_str(), entry.Error.c_str());
            return path;
        };

        // ヌル文字をパスに含めると、ログにキーと理由が残らない。
        if (entry.Name.find('\0') != String::npos)
        {
            return fail("AI/Archetypes/<name>.json", "name にヌル文字は使えません");
        }
        const String path = "AI/Archetypes/" + entry.Name + ".json";
        if (!BehaviorJson::IsValidName(entry.Name))
        {
            return fail(path, "name は半角英数字とアンダースコアだけで 1～64 文字にしてください");
        }

        auto parsed = MakeShared<AnimalArchetype>();
        String error;
        if (!ReadJsonFile(path, *parsed, ParseAnimalArchetypeJson, error))
        {
            return fail(path, error);
        }
        const auto& profile = parsed->Motion.LocomotionProfile;
        if (!profile.empty())
        {
            const auto asset = Core::Asset::AssetFileReader().Read(profile);
            if (!asset.Succeeded())
            {
                return fail(profile, String("motion.locomotion の") + ReadFailure(asset.Status));
            }
            String locomotionError;
            if (!Core::Locomotion::ParseQuadrupedLocomotionJson(asset.Blob.GetSpan(), parsed->Motion.LocomotionParams,
                                                               locomotionError))
            {
                return fail(profile, String("motion.locomotion の運動プロファイルが不正です。") + locomotionError);
            }
            parsed->Motion.bHasLocomotionParams = true;
        }

        // 読み直しに失敗した行動の古い定義と、新しい設定を組み合わせない。
        const auto& behavior = FindBehavior(parsed->BehaviorPath);
        if (!behavior.Error.empty())
        {
            return fail(behavior.Path, behavior.Error);
        }
        parsed->Behavior = behavior.Definition;
        entry.Archetype = std::move(parsed);
        entry.Error.clear();
        ++entry.Generation;
        return {};
    }

    uint32_t AnimalArchetypeCache::ReloadAll()
    {
        // 各定義を先に一度だけ更新する。参照先が変わった場合は FindBehavior が新しいパスだけを読む。
        for (auto& behavior : m_Behaviors)
        {
            behavior.Read();
        }

        Core::Container::VariableArray<String> failures;
        for (auto& entry : m_Entries)
        {
            auto path = Load(entry);
            if (!path.empty() && std::find(failures.begin(), failures.end(), path) == failures.end())
            {
                failures.push_back(std::move(path));
            }
        }

        // 参照元の設定が読めなくなった場合も、行動のファイル自体の失敗を報告する。
        for (const auto& behavior : m_Behaviors)
        {
            if (!behavior.Error.empty() && std::find(failures.begin(), failures.end(), behavior.Path) == failures.end())
            {
                failures.push_back(behavior.Path);
                m_LastError = behavior.Path + ": " + behavior.Error;
                NORVES_LOG_WARNING("AI", "行動の定義を読み込めません。%s", m_LastError.c_str());
            }
        }
        return static_cast<uint32_t>(failures.size());
    }

    uint32_t AnimalArchetypeCache::GetGeneration(AnsiStringView name) const
    {
        const auto* entry = FindEntry(name);
        return entry ? entry->Generation : 0;
    }

    void AnimalArchetypeCache::Clear()
    {
        m_Entries.clear();
        m_Behaviors.clear();
        m_LastError.clear();
    }
} // namespace NorvesLib::Modules::AI
