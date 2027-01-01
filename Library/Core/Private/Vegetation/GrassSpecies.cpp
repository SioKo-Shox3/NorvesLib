#include "Vegetation/GrassSpecies.h"

#include "FileStream/FileStream.h"
#include "Text/JsonDocument.h"
#include "Text/UnicodeText.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        bool Fail(Container::String* pOutError, const char* message, const char* field = nullptr)
        {
            if (pOutError != nullptr)
            {
                *pOutError = message;
                if (field != nullptr)
                {
                    *pOutError += ": ";
                    *pOutError += field;
                }
            }
            return false;
        }

        bool ReadFiniteFloat(JsonValue value, float& outValue)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) ||
                number < -std::numeric_limits<float>::max() || number > std::numeric_limits<float>::max())
            {
                return false;
            }
            outValue = static_cast<float>(number);
            return true;
        }

        bool ReadNumber(JsonValue object, const char* field, float& outValue, Container::String* pOutError)
        {
            if (!object.HasMember(field))
            {
                return true;
            }
            if (!ReadFiniteFloat(object.FindMember(field), outValue))
            {
                return Fail(pOutError, "有限の浮動小数点数を指定してください", field);
            }
            return true;
        }

        int HexDigit(Container::String::value_type value)
        {
            if (value >= '0' && value <= '9')
            {
                return value - '0';
            }
            if (value >= 'a' && value <= 'f')
            {
                return value - 'a' + 10;
            }
            if (value >= 'A' && value <= 'F')
            {
                return value - 'A' + 10;
            }
            return -1;
        }

        float SrgbToLinear(int value)
        {
            const float srgb = static_cast<float>(value) / 255.0f;
            return srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
        }

        bool ReadColor(JsonValue object, const char* field, Math::Vector3& outColor, Container::String* pOutError)
        {
            if (!object.HasMember(field))
            {
                return true;
            }
            const JsonValue value = object.FindMember(field);
            const Container::String& text = value.AsString();
            if (!value.IsString() || text.size() != 7 || text[0] != '#')
            {
                return Fail(pOutError, "色は #RRGGBB 形式で指定してください", field);
            }
            float channels[3];
            for (uint32_t channel = 0; channel < 3; ++channel)
            {
                const int high = HexDigit(text[1 + channel * 2]);
                const int low = HexDigit(text[2 + channel * 2]);
                if (high < 0 || low < 0)
                {
                    return Fail(pOutError, "色には 16 進数の 6 桁を指定してください", field);
                }
                channels[channel] = SrgbToLinear(high * 16 + low);
            }
            outColor = Math::Vector3(channels[0], channels[1], channels[2]);
            return true;
        }

        bool ReadDryness(JsonValue object, GrassDrynessResponse& outDryness, Container::String* pOutError,
                         uint8_t* pOverrideMask = nullptr)
        {
            if (!object.HasMember("dryness"))
            {
                return true;
            }
            const JsonValue dryness = object.FindMember("dryness");
            if (!dryness.IsObject())
            {
                return Fail(pOutError, "dryness はオブジェクトで指定してください");
            }
            if (!ReadColor(dryness, "color", outDryness.Color, pOutError))
            {
                return false;
            }

            for (const auto& field : GrassDrynessFields)
            {
                if (!dryness.HasMember(field.Name))
                {
                    continue;
                }
                // float に丸める前の値で範囲を調べ、境界の外の値を受け入れない。
                if (!ReadNumber(dryness, field.Name, outDryness.*(field.Member), nullptr) ||
                    dryness.FindMember(field.Name).AsNumber() < 0.0 ||
                    dryness.FindMember(field.Name).AsNumber() > 1.0)
                {
                    Container::String message = "dryness.";
                    message += field.Name;
                    message += " は有限かつ 0 以上 1 以下の数値で指定してください";
                    return Fail(pOutError, message.c_str());
                }
                if (pOverrideMask)
                {
                    *pOverrideMask |= field.OverrideBit;
                }
            }
            return true;
        }

        struct HabitatField
        {
            const char* Name;
            HabitatCondition Condition;
        };

        constexpr HabitatField HabitatFields[] =
        {
            {"wetness", HabitatCondition::Wetness},
            {"flow", HabitatCondition::Flow},
            {"sunlight", HabitatCondition::Sunlight},
            {"windExposure", HabitatCondition::WindExposure},
            {"soilDepth", HabitatCondition::SoilDepth},
            {"slopeDegrees", HabitatCondition::Slope},
            {"heightMeters", HabitatCondition::Height},
            {"waterDistanceMeters", HabitatCondition::WaterDistance}
        };
        static_assert(sizeof(HabitatFields) / sizeof(HabitatFields[0]) == HabitatConditionCount);

        bool ReadHabitatRange(JsonValue value, HabitatRange& range)
        {
            if (!value.IsArray() || value.GetArraySize() != 4)
            {
                return false;
            }
            float* points[] = {&range.Min, &range.IdealMin, &range.IdealMax, &range.Max};
            double previous = 0.0;
            for (size_t index = 0; index < 4; ++index)
            {
                const JsonValue point = value.GetArrayElement(index);
                // float に丸めると同じ値になる 2 点でも、逆順なら受け付けない。
                if (!ReadFiniteFloat(point, *points[index]) || (index > 0 && point.AsNumber() < previous))
                {
                    return false;
                }
                previous = point.AsNumber();
            }
            return IsValidHabitatRange(range);
        }

        bool ReadHabitat(JsonValue object, GrassSpecies& outSpecies, Container::String* pOutError)
        {
            const JsonValue habitat = object.FindMember("habitat");
            if (!habitat.IsValid())
            {
                return true;
            }

            const auto failHabitat = [&](const char* field, const char* reason)
            {
                if (pOutError != nullptr)
                {
                    *pOutError = "種 ";
                    *pOutError += outSpecies.Name.empty() ? "(名前なし)" : outSpecies.Name.c_str();
                    *pOutError += " の habitat";
                    if (field != nullptr)
                    {
                        *pOutError += ".";
                        *pOutError += field;
                    }
                    *pOutError += reason;
                }
                return false;
            };
            if (!habitat.IsObject())
            {
                return failHabitat(nullptr, " はオブジェクトで指定してください");
            }

            HabitatRule& rule = outSpecies.Habitat;
            for (size_t index = 0; index < habitat.GetObjectSize(); ++index)
            {
                const Container::String& name = habitat.GetMemberName(index);
                const JsonValue value = habitat.GetMemberValue(index);
                if (name == "noiseAmplitude")
                {
                    if (!ReadFiniteFloat(value, rule.NoiseAmplitude) ||
                        value.AsNumber() < 0.0 || value.AsNumber() > 1.0)
                    {
                        return failHabitat(name.c_str(), " は有限の 0 以上 1 以下の数で指定してください");
                    }
                    continue;
                }
                if (name == "noiseScaleMeters")
                {
                    if (!ReadFiniteFloat(value, rule.NoiseScaleMeters) || rule.NoiseScaleMeters <= 0.0f)
                    {
                        return failHabitat(name.c_str(), " は有限の正の数で指定してください");
                    }
                    continue;
                }

                HabitatCondition condition = HabitatCondition::Count;
                for (const HabitatField& field : HabitatFields)
                {
                    if (name == field.Name)
                    {
                        condition = field.Condition;
                        break;
                    }
                }
                if (condition == HabitatCondition::Count)
                {
                    return failHabitat(name.c_str(), " は不明な欄です");
                }
                HabitatRange range;
                if (!ReadHabitatRange(value, range))
                {
                    return failHabitat(name.c_str(), " は有限の 4 個の数を昇順に並べた配列で指定してください");
                }
                rule.SetRange(condition, range);
            }
            outSpecies.bHasHabitat = true;
            return true;
        }

        bool ReplaceNonFiniteNumbers(Container::String& text)
        {
            using TextDetail::IsJsonDigit;
            const auto isWordChar = [](char ch)
            {
                return IsJsonDigit(ch) || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       ch == '+' || ch == '-' || ch == '.';
            };

            bool replaced = false;
            auto cursor = text.begin();
            const auto end = text.end();
            while (cursor != end)
            {
                const auto begin = cursor;
                const char ch = *cursor++;
                if (ch == '"')
                {
                    while (cursor != end)
                    {
                        const char unit = *cursor++;
                        if (unit == '"')
                        {
                            break;
                        }
                        if (unit == '\\' && cursor != end)
                        {
                            ++cursor;
                        }
                    }
                    continue;
                }
                if (!isWordChar(ch))
                {
                    continue;
                }
                while (cursor != end && isWordChar(*cursor))
                {
                    ++cursor;
                }

                double value = 0.0;
                const auto parsed = std::from_chars(begin, cursor, value, std::chars_format::general);
                const bool outOfRange = parsed.ec == std::errc::result_out_of_range;
                const bool nonFinite = parsed.ec == std::errc{} && !std::isfinite(value);
                if (parsed.ptr != cursor || (!outOfRange && !nonFinite) || cursor - begin < 2)
                {
                    continue;
                }

                // from_chars が許す余分な先頭の 0 や整数部・小数部の欠落は JSON の文法エラーとして残す。
                const auto integer = ch == '-' ? begin + 1 : begin;
                const auto dot = std::find(integer, cursor, '.');
                if (dot == integer || (*integer == '0' && integer + 1 != cursor && IsJsonDigit(integer[1])) ||
                    (dot != cursor && (dot + 1 == cursor || !IsJsonDigit(dot[1]))))
                {
                    continue;
                }

                // 空文字列なら habitat の数値・配列・オブジェクトのどの検査でも必ず拒否される。
                begin[0] = '"';
                begin[1] = '"';
                std::fill(begin + 2, cursor, ' ');
                replaced = true;
            }
            return replaced;
        }

        bool DiagnoseHabitatNumbers(const Container::String& jsonText, Container::String* pOutError)
        {
            Container::String copy = jsonText;
            if (!ReplaceNonFiniteNumbers(copy))
            {
                return false;
            }
            JsonDocument document;
            if (!JsonDocument::TryParse(copy, document))
            {
                return false;
            }
            const JsonValue species = document.GetRoot().FindMember("species");
            if (!species.IsArray())
            {
                return false;
            }
            for (size_t index = 0; index < species.GetArraySize(); ++index)
            {
                const JsonValue object = species.GetArrayElement(index);
                if (!object.IsObject())
                {
                    continue;
                }
                GrassSpecies entry;
                const JsonValue name = object.FindMember("name");
                if (name.IsString())
                {
                    entry.Name = name.AsString();
                }
                if (!ReadHabitat(object, entry, pOutError))
                {
                    return true;
                }
            }
            return false;
        }

        bool ReadSpecies(JsonValue object, GrassSpecies& outSpecies, Container::String* pOutError)
        {
            if (!object.IsObject())
            {
                return Fail(pOutError, "species の各要素はオブジェクトで指定してください");
            }
            if (object.HasMember("name"))
            {
                const JsonValue name = object.FindMember("name");
                if (!name.IsString())
                {
                    return Fail(pOutError, "name は文字列で指定してください");
                }
                outSpecies.Name = name.AsString();
            }
            if (!ReadHabitat(object, outSpecies, pOutError))
            {
                return false;
            }

            struct NumberField
            {
                const char* Name;
                float GrassSpecies::* Member;
            };
            const NumberField fields[] = {
                {"heightMinMeters", &GrassSpecies::HeightMinMeters},
                {"heightMaxMeters", &GrassSpecies::HeightMaxMeters},
                {"bladeWidthMeters", &GrassSpecies::BladeWidthMeters},
                {"bend", &GrassSpecies::Bend},
                {"stiffness", &GrassSpecies::Stiffness},
                {"roughness", &GrassSpecies::Roughness},
                {"windResponse", &GrassSpecies::WindResponse},
                {"trampleResponse", &GrassSpecies::TrampleResponse},
                {"wetRoughness", &GrassSpecies::WetRoughness},
                {"wetDroop", &GrassSpecies::WetDroop},
                {"opacity", &GrassSpecies::Opacity},
                {"bladesPerSquareMeter", &GrassSpecies::BladesPerSquareMeter}
            };
            for (const NumberField& field : fields)
            {
                if (!ReadNumber(object, field.Name, outSpecies.*(field.Member), pOutError))
                {
                    return false;
                }
            }
            if (outSpecies.HeightMinMeters > outSpecies.HeightMaxMeters)
            {
                return Fail(pOutError, "heightMinMeters は heightMaxMeters 以下にしてください");
            }
            if (!ReadColor(object, "rootColor", outSpecies.RootColor, pOutError) ||
                !ReadColor(object, "tipColor", outSpecies.TipColor, pOutError) ||
                !ReadColor(object, "wetColor", outSpecies.WetColor, pOutError))
            {
                return false;
            }
            if (object.HasMember("lod"))
            {
                const JsonValue lod = object.FindMember("lod");
                if (!lod.IsArray() || lod.GetArraySize() != GrassLodPointCount)
                {
                    return Fail(pOutError, "lod は 4 個の配列で指定してください");
                }
                for (uint32_t index = 0; index < GrassLodPointCount; ++index)
                {
                    const JsonValue point = lod.GetArrayElement(index);
                    GrassLodPoint& output = outSpecies.Lod[index];
                    if (!point.IsObject())
                    {
                        return Fail(pOutError, "lod の各要素はオブジェクトで指定してください");
                    }
                    if (!ReadNumber(point, "distanceMeters", output.DistanceMeters, pOutError) ||
                        !ReadNumber(point, "keepFraction", output.KeepFraction, pOutError))
                    {
                        return false;
                    }
                    if (index > 0 && output.DistanceMeters <= outSpecies.Lod[index - 1].DistanceMeters)
                    {
                        return Fail(pOutError, "lod の距離は重複のない昇順にしてください");
                    }
                }
            }
            return ReadDryness(object, outSpecies.Dryness, pOutError, &outSpecies.DrynessOverrideMask);
        }
    }

    const GrassSpecies* GrassSpeciesTable::Find(uint32_t speciesId) const
    {
        return speciesId < m_Species.size() ? &m_Species[speciesId] : nullptr;
    }

    uint32_t GrassSpeciesTable::GetCount() const
    {
        return static_cast<uint32_t>(m_Species.size());
    }

    bool GrassSpeciesTable::Add(const GrassSpecies& species)
    {
        if (m_Species.size() >= GrassSpeciesMaxCount)
        {
            return false;
        }
        m_Species.push_back(species);
        return true;
    }

    const Container::VariableArray<GrassSpecies>& GrassSpeciesTable::GetAll() const
    {
        return m_Species;
    }

    bool TryParseGrassSpeciesTable(const Container::String& jsonText, GrassSpeciesTable& outTable,
                                  Container::String* pOutError)
    {
        if (pOutError != nullptr)
        {
            pOutError->clear();
        }
        JsonDocument document;
        if (!JsonDocument::TryParse(jsonText, document))
        {
            if (pOutError != nullptr && DiagnoseHabitatNumbers(jsonText, pOutError))
            {
                return false;
            }
            return Fail(pOutError, "草種別の JSON を解析できません");
        }
        const JsonValue root = document.GetRoot();
        if (!root.IsObject())
        {
            return Fail(pOutError, "草種別の JSON のルートはオブジェクトで指定してください");
        }
        if (root.HasMember("version"))
        {
            const JsonValue version = root.FindMember("version");
            if (!version.IsNumber() || version.AsNumber() != 0.0)
            {
                return Fail(pOutError, "草種別の version は 0 を指定してください");
            }
        }
        const JsonValue species = root.FindMember("species");
        if (!species.IsArray() || species.GetArraySize() == 0 || species.GetArraySize() > GrassSpeciesMaxCount)
        {
            return Fail(pOutError, "species は 1 個以上 64 個以下の配列で指定してください");
        }
        GrassDrynessResponse defaultDryness;
        if (!ReadDryness(root, defaultDryness, pOutError))
        {
            return false;
        }
        GrassSpeciesTable parsedTable(defaultDryness);
        for (size_t index = 0; index < species.GetArraySize(); ++index)
        {
            GrassSpecies entry;
            entry.Dryness = defaultDryness;
            if (!ReadSpecies(species.GetArrayElement(index), entry, pOutError) || !parsedTable.Add(entry))
            {
                return false;
            }
        }
        outTable = std::move(parsedTable);
        return true;
    }

    bool TryLoadGrassSpeciesTable(const char* filePath, GrassSpeciesTable& outTable, Container::String* pOutError)
    {
        if (filePath == nullptr || filePath[0] == '\0')
        {
            return Fail(pOutError, "草種別のファイルパスを指定してください");
        }
        auto stream = FileStream::FileStream::CreateUnique(Container::String(filePath),
            FileStream::FileMode::Read, FileStream::FileAccess::Read);
        if (!stream || !stream->IsOpen())
        {
            return Fail(pOutError, "草種別のファイルを開けません");
        }
        const int64_t size = stream->GetSize();
        Container::String text = stream->ReadString();
        if (size < 0 || static_cast<uint64_t>(size) != text.size())
        {
            return Fail(pOutError, "草種別のファイル全体を読み込めません");
        }
        // 同梱 JSON を含め、UTF-8 の BOM は JSON 解析の前に除去する。
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        {
            text = text.substr(3);
        }
        return TryParseGrassSpeciesTable(text, outTable, pOutError);
    }
} // namespace NorvesLib::Core::Vegetation
