// 天候表の読み込み、環境状態からの行の選択、最後の正常値を保つ再読み込みを実装する。
#include "Cinematic/PostProcessWeatherMap.h"

#include "Asset/TextAssetReloadTracker.h"
#include "Environment/EnvironmentState.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using Core::Container::String;
        using Core::JsonValue;

        // 軸に対応する JSON の欄、行の区間、環境入力を読み込みと評価で共有する。
        struct AxisField
        {
            PostProcessWeatherAxis Axis;
            const char* Key;
            double UpperLimit;
            PostProcessWeatherRange PostProcessWeatherEntry::*Range;
            float PostProcessWeatherInputs::*Input;
        };

        constexpr AxisField Axes[] = {
            {PostProcessWeatherAxis::Rain, "rain", 1.0, &PostProcessWeatherEntry::Rain, &PostProcessWeatherInputs::RainIntensity},
            {PostProcessWeatherAxis::Cloud, "cloud", 1.0, &PostProcessWeatherEntry::Cloud, &PostProcessWeatherInputs::CloudCover},
            {PostProcessWeatherAxis::Fog, "fog", std::numeric_limits<float>::max(), &PostProcessWeatherEntry::Fog, &PostProcessWeatherInputs::FogDensity}
        };

        bool Fail(String& error, const String& path, const String& reason)
        {
            error = path + TEXT(": ") + reason;
            return false;
        }

        bool CheckObject(JsonValue object, const String& path, std::initializer_list<const char*> allowed, String& error)
        {
            if (!object.IsObject())
            {
                return Fail(error, path, TEXT("オブジェクトが必要です"));
            }
            for (size_t index = 0; index < object.GetObjectSize(); ++index)
            {
                const auto& key = object.GetMemberName(index);
                if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
                {
                    return Fail(error, path + TEXT(".") + key, TEXT("未知の欄です"));
                }
                for (size_t earlier = 0; earlier < index; ++earlier)
                {
                    if (key == object.GetMemberName(earlier))
                    {
                        return Fail(error, path + TEXT(".") + key, TEXT("欄が重複しています"));
                    }
                }
            }
            return true;
        }

        bool IsNumberInRange(JsonValue value, double upperLimit)
        {
            return value.IsNumber() && value.AsNumber() >= 0.0 && value.AsNumber() <= upperLimit;
        }

        bool ReadPair(JsonValue value, const String& path, double upperLimit, bool requireOrdered,
            float& first, float& second, String& error)
        {
            if (!value.IsArray() || value.GetArraySize() != 2)
            {
                return Fail(error, path, TEXT("数値を 2 つ並べた配列が必要です"));
            }
            const auto left = value.GetArrayElement(0);
            const auto right = value.GetArrayElement(1);
            if (!IsNumberInRange(left, upperLimit))
            {
                return Fail(error, path + TEXT("[0]"), TEXT("許容範囲内の数値が必要です"));
            }
            if (!IsNumberInRange(right, upperLimit))
            {
                return Fail(error, path + TEXT("[1]"), TEXT("許容範囲内の数値が必要です"));
            }
            if (requireOrdered && left.AsNumber() > right.AsNumber())
            {
                return Fail(error, path, TEXT("区間の下限が上限を超えています"));
            }
            first = static_cast<float>(left.AsNumber());
            second = static_cast<float>(right.AsNumber());
            return true;
        }

        bool ReadRange(JsonValue row, const String& path, const char* key, double upperLimit, bool requireOrdered,
            PostProcessWeatherRange& range, String& error)
        {
            const auto pair = row.FindMember(key);
            if (!pair.IsValid())
            {
                return true;
            }
            range.bSet = ReadPair(pair, path + TEXT(".") + key, upperLimit, requireOrdered, range.Min, range.Max, error);
            return range.bSet;
        }

        bool IsProfileCharacter(TCHAR ch)
        {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        }

        bool ReadEntry(JsonValue row, const String& path, PostProcessWeatherEntry& entry, String& error)
        {
            if (!CheckObject(row, path, {"profile", "rain", "cloud", "fog", "hours", "axis", "weight"}, error))
            {
                return false;
            }
            const auto profile = row.FindMember("profile");
            const auto& name = profile.AsString();
            if (!profile.IsString() || name.empty() || name.size() > 64 ||
                !std::all_of(name.begin(), name.end(), IsProfileCharacter))
            {
                return Fail(error, path + TEXT(".profile"), TEXT("英数字と _、- からなる 1〜64 文字の名前が必要です"));
            }
            entry.Profile = name;

            const auto axis = row.FindMember("axis");
            const auto& axisName = axis.AsString();
            bool foundAxis = false;
            for (const auto& field : Axes)
            {
                auto& range = entry.*field.Range;
                if (!ReadRange(row, path, field.Key, field.UpperLimit, true, range, error))
                {
                    return false;
                }
                if (axis.IsValid() ? axisName == field.Key : field.Axis == PostProcessWeatherAxis::Rain)
                {
                    if (!range.bSet)
                    {
                        return Fail(error, path + TEXT(".") + field.Key, TEXT("重みの補間軸には区間が必要です"));
                    }
                    entry.Axis = field.Axis;
                    foundAxis = true;
                }
            }
            if (!foundAxis)
            {
                return Fail(error, path + TEXT(".axis"), TEXT("rain、cloud、fog のいずれかの文字列が必要です"));
            }
            if (!ReadRange(row, path, "hours", 24.0, false, entry.Hours, error))
            {
                return false;
            }
            const auto weight = row.FindMember("weight");
            return !weight.IsValid() || ReadPair(weight, path + TEXT(".weight"), 1.0, false,
                entry.WeightAtMin, entry.WeightAtMax, error);
        }

        bool Contains(const PostProcessWeatherRange& range, float value)
        {
            return !range.bSet || (value >= range.Min && value <= range.Max);
        }

        bool MatchesHours(const PostProcessWeatherRange& range, float hours)
        {
            if (range.bSet && range.Min > range.Max)
            {
                return (hours >= range.Min && hours <= 24.0f) || (hours >= 0.0f && hours <= range.Max);
            }
            return Contains(range, hours);
        }

        float FiniteOr(float value, float fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }
    }

    PostProcessWeatherInputs MakePostProcessWeatherInputs(const Core::Environment::EnvironmentState& state)
    {
        return {state.RainIntensity, state.CloudCover, state.FogDensityAtBaseHeight, state.TimeOfDayHours};
    }

    bool ParsePostProcessWeatherMapJson(Core::Container::Span<const uint8_t> bytes, PostProcessWeatherMap& outMap,
        Core::Container::String& outError)
    {
        outError.clear();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = {bytes.data() + 3, bytes.size() - 3};
        }
        Core::JsonDocument document;
        String parseError;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document, &parseError))
        {
            return Fail(outError, "$", String(TEXT("JSON を解析できません: ")) + parseError);
        }
        const auto root = document.GetRoot();
        if (!CheckObject(root, "$", {"schema", "blendSeconds", "entries"}, outError))
        {
            return false;
        }
        const auto schema = root.FindMember("schema");
        if (!schema.IsString() || schema.AsString() != "postprocess-weather.v1")
        {
            return Fail(outError, "$.schema", TEXT("文字列 postprocess-weather.v1 が必要です"));
        }

        PostProcessWeatherMap map;
        const auto blend = root.FindMember("blendSeconds");
        if (blend.IsValid())
        {
            if (!IsNumberInRange(blend, 60.0))
            {
                return Fail(outError, "$.blendSeconds", TEXT("0〜60 秒の数値が必要です"));
            }
            map.BlendSeconds = static_cast<float>(blend.AsNumber());
        }
        const auto entries = root.FindMember("entries");
        if (!entries.IsArray() || entries.GetArraySize() > 32)
        {
            return Fail(outError, "$.entries", TEXT("0〜32 行の配列が必要です"));
        }
        map.Entries.reserve(entries.GetArraySize());
        for (size_t index = 0; index < entries.GetArraySize(); ++index)
        {
            char path[32];
            std::snprintf(path, sizeof(path), "$.entries[%zu]", index);
            PostProcessWeatherEntry entry;
            if (!ReadEntry(entries.GetArrayElement(index), path, entry, outError))
            {
                return false;
            }
            map.Entries.push_back(std::move(entry));
        }
        outMap = std::move(map);
        return true;
    }

    PostProcessWeatherChoice EvaluatePostProcessWeatherMap(const PostProcessWeatherMap& map,
        const PostProcessWeatherInputs& inputs)
    {
        const PostProcessWeatherInputs values = {FiniteOr(inputs.RainIntensity, 0.0f), FiniteOr(inputs.CloudCover, 0.0f),
            FiniteOr(inputs.FogDensity, 0.0f), FiniteOr(inputs.TimeOfDayHours, 12.0f)};
        for (const auto& entry : map.Entries)
        {
            if (!MatchesHours(entry.Hours, values.TimeOfDayHours))
            {
                continue;
            }
            bool matches = true;
            float t = 1.0f;
            for (const auto& field : Axes)
            {
                const auto& range = entry.*field.Range;
                const float value = values.*field.Input;
                if (!Contains(range, value))
                {
                    matches = false;
                    break;
                }
                if (entry.Axis == field.Axis && range.Max != range.Min)
                {
                    t = std::clamp((value - range.Min) / (range.Max - range.Min), 0.0f, 1.0f);
                }
            }
            if (matches)
            {
                return {true, entry.Profile, std::lerp(entry.WeightAtMin, entry.WeightAtMax, t)};
            }
        }
        return {};
    }

    PostProcessWeatherMapSource::PostProcessWeatherMapSource() = default;
    PostProcessWeatherMapSource::~PostProcessWeatherMapSource() = default;
    PostProcessWeatherMapSource::PostProcessWeatherMapSource(PostProcessWeatherMapSource&&) noexcept = default;
    PostProcessWeatherMapSource& PostProcessWeatherMapSource::operator=(PostProcessWeatherMapSource&&) noexcept = default;

    bool PostProcessWeatherMapSource::SetSource(const Core::Container::AnsiString& assetRoot,
        Core::Container::AnsiStringView path)
    {
        m_Tracker.reset();
        m_Map = {};
        m_LastError.clear();
        m_bHasMap = false;
        m_bReadFailed = false;
        auto tracker = Core::Container::MakeUnique<Core::Asset::TextAssetReloadTracker>(assetRoot);
        if (!tracker->SetPath(path))
        {
            m_LastError = TEXT("天候表のパスが不正です。Assets からの相対パスが必要です");
            return false;
        }
        m_Tracker = std::move(tracker);
        return true;
    }

    bool PostProcessWeatherMapSource::Poll(double deltaSeconds)
    {
        if (!m_Tracker)
        {
            return false;
        }
        Core::Asset::AssetBlob blob;
        const auto result = m_Tracker->Poll(deltaSeconds, blob);
        if (result == Core::Asset::TextAssetPollResult::Changed)
        {
            m_bReadFailed = false;
            if (!ParsePostProcessWeatherMapJson(blob.GetSpan(), m_Map, m_LastError))
            {
                NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_WEATHER_MAP invalid=1 path=%s 天候表が不正なため以前の値を保持します: %s",
                    m_Tracker->GetPath().c_str(), m_LastError.c_str());
                return false;
            }
            m_bHasMap = true;
            return true;
        }
        if (result == Core::Asset::TextAssetPollResult::ReadFailed)
        {
            if (!m_bReadFailed)
            {
                m_LastError = TEXT("天候表を読み込めません: ");
                m_LastError += m_Tracker->GetPath().c_str();
                NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_WEATHER_MAP readFailed=1 path=%s 天候表を読めないため以前の値を保持します",
                    m_Tracker->GetPath().c_str());
                m_bReadFailed = true;
            }
        }
        else if (result == Core::Asset::TextAssetPollResult::Unchanged && m_bReadFailed)
        {
            m_LastError.clear();
            m_bReadFailed = false;
        }
        return false;
    }
}
