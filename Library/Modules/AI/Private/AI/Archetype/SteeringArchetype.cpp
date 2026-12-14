// アーキタイプの JSON を検証し、操舵と知覚の設定を論理パスごとに保持する。
#include "AI/Archetype/SteeringArchetype.h"

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include <charconv>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Container::Span;
        using Core::Container::String;
        using Core::JsonDocument;
        using Core::JsonValue;

        bool Fail(String& error, const String& path, const char* reason)
        {
            error = path + TEXT(" ") + reason;
            return false;
        }

        String ElementPath(const String& path, size_t index)
        {
            char suffix[32];
            std::snprintf(suffix, sizeof(suffix), "[%zu]", index);
            return path + suffix;
        }

        // 共通の JSON 解析器は double の範囲外の数で文書全体を破棄する。
        // その場合もキーを示せるよう、入れ子の深さと数値トークンを先に確かめる。
        struct JsonScope
        {
            bool IsArray;
            size_t Index;
            Span<const uint8_t> QuotedKey;
        };

        String ScopePath(Span<const JsonScope> scopes)
        {
            String path;
            for (const auto& scope : scopes)
            {
                if (scope.IsArray)
                {
                    path = ElementPath(path, scope.Index);
                }
                else if (!scope.QuotedKey.empty())
                {
                    JsonDocument key;
                    if (JsonDocument::TryParseUtf8(scope.QuotedKey, key))
                    {
                        if (!path.empty())
                            path += TEXT(".");
                        path += key.GetRoot().AsString();
                    }
                }
            }
            return path.empty() ? String(TEXT("$")) : path;
        }

        bool CheckJsonTokens(Span<const uint8_t> json, String& error)
        {
            JsonScope scopes[16]{};
            size_t depth = 0;
            for (size_t i = 0; i < json.size();)
            {
                const size_t start = i;
                const auto ch = json[i++];
                if (ch == '"')
                {
                    while (i < json.size())
                    {
                        const auto unit = json[i++];
                        if (unit == '"')
                            break;
                        if (unit == '\\' && i < json.size())
                            ++i;
                    }
                    if (depth && !scopes[depth - 1].IsArray)
                        scopes[depth - 1].QuotedKey = {json.data() + start, i - start};
                }
                else if (ch == '{' || ch == '[')
                {
                    if (depth == std::size(scopes))
                        return Fail(error, ScopePath({scopes, depth}), "の入れ子が深すぎます");
                    scopes[depth++] = {ch == '[', 0, {}};
                }
                else if (ch == '}' || ch == ']')
                {
                    if (depth == 0 || scopes[depth - 1].IsArray != (ch == ']'))
                        return Fail(error, ScopePath({scopes, depth}), "の括弧が対応していません");
                    --depth;
                }
                else if (ch == ',' && depth && scopes[depth - 1].IsArray)
                {
                    ++scopes[depth - 1].Index;
                }
                else if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' ||
                         ch == 'I' || ch == 'i' || ch == 'N' || ch == 'n')
                {
                    const char* begin = reinterpret_cast<const char*>(json.data() + start);
                    const char* end = begin + (json.size() - start);
                    double number = 0;
                    const auto parsed = std::from_chars(begin + (ch == '+'), end, number);
                    if (parsed.ec == std::errc::result_out_of_range || !std::isfinite(number))
                        return Fail(error, ScopePath({scopes, depth}), "には表現可能な有限の数値が必要です");
                    if (parsed.ec == std::errc{})
                        i = start + static_cast<size_t>(parsed.ptr - begin);
                }
            }
            return true;
        }

        template<typename ReadMember>
        bool ReadObject(JsonValue object, const String& path, String& error, ReadMember readMember)
        {
            if (!object.IsObject())
                return Fail(error, path.empty() ? String(TEXT("$")) : path, "はオブジェクトで指定してください");

            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                const String key = path.empty() ? name : path + TEXT(".") + name;
                for (size_t previous = 0; previous < i; ++previous)
                {
                    if (object.GetMemberName(previous) == name)
                        return Fail(error, key, "が重複しています");
                }
                if (!readMember(name, key, object.GetMemberValue(i)))
                    return false;
            }
            return true;
        }

        bool ReadNumber(JsonValue value, const String& path, bool allowNegative, float& out, String& error)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
                return Fail(error, path, "には float で表現可能な有限の数値が必要です");
            if (!allowNegative && number < 0)
                return Fail(error, path, "が負です");
            out = static_cast<float>(number);
            return true;
        }

        bool ReadArray(JsonValue value, const String& path, Span<float> numbers, bool allowNegative, String& error)
        {
            if (!value.IsArray() || value.GetArraySize() != numbers.size())
                return Fail(error, path, numbers.size() == 3 ? "は数値3個の配列で指定してください"
                                                             : "は数値4個の配列で指定してください");
            for (size_t i = 0; i < numbers.size(); ++i)
            {
                if (!ReadNumber(value.GetArrayElement(i), ElementPath(path, i), allowNegative, numbers[i], error))
                    return false;
            }
            return true;
        }

        struct NumberField
        {
            const char* Name;
            float* Destination;
            size_t Count = 1;
        };

        bool ReadSettings(JsonValue object, const String& path, std::initializer_list<NumberField> fields, String& error)
        {
            return ReadObject(object, path, error, [&](const String& name, const String& key, JsonValue value)
            {
                for (const auto& field : fields)
                {
                    if (name == field.Name)
                    {
                        if (field.Count == 1)
                            return ReadNumber(value, key, false, *field.Destination, error);
                        return ReadArray(value, key, {field.Destination, field.Count}, false, error);
                    }
                }
                return Fail(error, key, "は未知のキーです");
            });
        }

        bool ReadFlight(JsonValue object, Flight::FlightParams& flight, String& error)
        {
            if (!ReadSettings(object, "flight", {
                    {"minAltitude", &flight.MinAltitude},
                    {"maxAltitude", &flight.MaxAltitude},
                    {"cruiseAltitude", &flight.CruiseAltitude},
                    {"maxSpeed", &flight.MaxSpeed},
                    {"minAirSpeed", &flight.MinAirSpeed},
                    {"maxAcceleration", &flight.MaxAcceleration},
                    {"turnRateBySpeed", flight.TurnRateBySpeed, std::size(flight.TurnRateBySpeed)},
                    {"maxClimbRate", &flight.MaxClimbRate},
                    {"maxDescentRate", &flight.MaxDescentRate},
                    {"maxBankAngle", &flight.MaxBankAngle},
                    {"bankRate", &flight.BankRate},
                    {"bodyRadius", &flight.BodyRadius},
                    {"avoidLookAheadTime", &flight.AvoidLookAheadTime},
                    {"avoidSkin", &flight.AvoidSkin},
                    {"altitudeLookAhead", &flight.AltitudeLookAhead},
                    {"takeoffClimbSpeed", &flight.TakeoffClimbSpeed},
                    {"landingApproachHeight", &flight.LandingApproachHeight},
                    {"landingStartRadius", &flight.LandingStartRadius},
                    {"landingDescentSpeed", &flight.LandingDescentSpeed},
                    {"perchArriveRadius", &flight.PerchArriveRadius},
                    {"wanderAltitudeRate", &flight.WanderAltitudeRate}}, error))
                return false;

            if (flight.MinAltitude >= flight.MaxAltitude)
                return Fail(error, "flight.minAltitude", "は flight.maxAltitude より小さくしてください");
            // float への丸めで高度帯のわずかに外にある入力を許さない。
            const double min = object.FindMember("minAltitude").AsNumber(flight.MinAltitude);
            const double max = object.FindMember("maxAltitude").AsNumber(flight.MaxAltitude);
            const double cruise = object.FindMember("cruiseAltitude").AsNumber(flight.CruiseAltitude);
            if (cruise < min || cruise > max)
                return Fail(error, "flight.cruiseAltitude", "が flight.minAltitude と flight.maxAltitude の範囲外です");
            if (flight.MaxBankAngle <= 0 || flight.MaxBankAngle >= std::numbers::pi / 2)
                return Fail(error, "flight.maxBankAngle", "は 0 より大きく π/2 より小さくしてください");
            if (flight.BodyRadius <= 0)
                return Fail(error, "flight.bodyRadius", "は 0 より大きくしてください");
            if (flight.PerchArriveRadius <= 0)
                return Fail(error, "flight.perchArriveRadius", "は 0 より大きくしてください");
            if (flight.MaxSpeed <= 0)
                return Fail(error, "flight.maxSpeed", "は 0 より大きくしてください");
            flight = Flight::SanitizeFlightParams(flight);
            return true;
        }

        bool ReadPerches(JsonValue value, SteeringArchetype& archetype, String& error)
        {
            if (!value.IsArray())
                return Fail(error, "perches", "は座標の配列で指定してください");
            archetype.Perches.reserve(value.GetArraySize());
            for (size_t i = 0; i < value.GetArraySize(); ++i)
            {
                float position[3];
                if (!ReadArray(value.GetArrayElement(i), ElementPath("perches", i), position, true, error))
                    return false;
                archetype.Perches.emplace_back(position[0], position[1], position[2]);
            }
            return true;
        }
    }

    bool ParseSteeringArchetypeJson(Core::Container::Span<const uint8_t> json, SteeringArchetype& out,
                                    Core::Container::String& error)
    {
        out = {};
        error.clear();
        if (!json.data() || json.empty())
            return Fail(error, "$", "の JSON が空です");
        if (json.size() >= 3 && json[0] == 0xef && json[1] == 0xbb && json[2] == 0xbf)
            json = {json.data() + 3, json.size() - 3};
        if (!CheckJsonTokens(json, error))
            return false;
        JsonDocument document;
        if (!JsonDocument::TryParseUtf8(json, document))
            return Fail(error, "$", "の JSON の構文または文字コードが不正です");

        SteeringArchetype parsed;
        const auto root = document.GetRoot();
        if (!ReadObject(root, {}, error, [&](const String& name, const String& key, JsonValue value)
        {
            if (name == "schema")
            {
                if (!value.IsString() || value.AsString() != "ai.steering-archetype.v1")
                    return Fail(error, key, "には文字列 ai.steering-archetype.v1 を指定してください");
                return true;
            }
            if (name == "flight")
            {
                parsed.bHasFlight = true;
                return ReadFlight(value, parsed.Flight, error);
            }
            if (name == "flock")
            {
                parsed.bHasFlock = true;
                auto& flock = parsed.Flock;
                return ReadSettings(value, key, {
                    {"separation", &flock.SeparationWeight},
                    {"alignment", &flock.AlignmentWeight},
                    {"cohesion", &flock.CohesionWeight},
                    {"radius", &flock.Radius},
                    {"heightBand", &flock.HeightBand}}, error);
            }
            if (name == "perches")
                return ReadPerches(value, parsed, error);
            if (name == "perception")
            {
                if (!ReadSettings(value, key, {{"eyeHeight", &parsed.EyeHeight}}, error))
                    return false;
                parsed.bHasEyeHeight = value.HasMember("eyeHeight");
                return true;
            }
            return Fail(error, key, "は未知のキーです");
        }))
            return false;
        if (!root.HasMember("schema"))
            return Fail(error, "schema", "がありません");
        out = std::move(parsed);
        return true;
    }

    const SteeringArchetype* SteeringArchetypeCache::Find(Core::Container::AnsiStringView logicalPath)
    {
        if (logicalPath.empty())
            return nullptr;
        for (const auto& entry : m_Entries)
        {
            if (Core::Container::AnsiStringView(entry.Path) == logicalPath)
                return entry.Archetype.get();
        }

        auto& entry = m_Entries.emplace_back();
        entry.Path = String(logicalPath);
        const auto asset = Core::Asset::AssetFileReader().Read(logicalPath);
        if (!asset.Succeeded())
        {
            NORVES_LOG_WARNING("AI", "操舵アーキタイプ %s を読み込めません。", entry.Path.c_str());
            return nullptr;
        }
        auto archetype = Core::Container::MakeUnique<SteeringArchetype>();
        String error;
        if (!ParseSteeringArchetypeJson(asset.Blob.GetSpan(), *archetype, error))
        {
            NORVES_LOG_WARNING("AI", "操舵アーキタイプ %s が不正です。%s", entry.Path.c_str(), error.c_str());
            return nullptr;
        }
        entry.Archetype = std::move(archetype);
        return entry.Archetype.get();
    }
}
