// cook と実行時で共通のファー材質の JSON を読み書きする。
#include "Asset/FurMaterialJson.h"

#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"

#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using Container::AnsiString;
        using Rendering::FurLodLevel;
        using Rendering::FurParams;
        using Rendering::FurRegion;
        using CookedFurMaterialFormatV0::IsValidTexturePath;

        // FurMaterialTextureSlot の順。省略と null はどちらも参照なし。
        constexpr const char* TextureKeys[] = {"albedo", "normal", "length", "flow", "densityClump", "region"};
        static_assert(std::size(TextureKeys) == FurMaterialTextureSlotCount);

        // 配列の前後で表を分け、読み込み、書き出し、読み直した値の比較で同じ定義を使う。
        template <typename T>
        struct FloatField
        {
            const char* Key;
            float T::*Member;
        };

        constexpr FloatField<FurParams> StrandFields[] = {
            {"maxLengthMeters", &FurParams::MaxLengthMeters},
            {"lengthScale", &FurParams::LengthScale},
            {"strandDensity", &FurParams::StrandDensity},
            {"clumpSize", &FurParams::ClumpSize},
            {"clumpStrength", &FurParams::ClumpStrength},
            {"rootRadius", &FurParams::RootRadius},
            {"tipRadius", &FurParams::TipRadius},
            {"thicknessExponent", &FurParams::ThicknessExponent},
        };
        constexpr FloatField<FurParams> ShadingFields[] = {
            {"undercoatAlbedoMix", &FurParams::UndercoatAlbedoMix},
            {"aoRoot", &FurParams::AoRoot},
            {"aoExponent", &FurParams::AoExponent},
            {"tilt", &FurParams::Tilt},
            {"windResponse", &FurParams::WindResponse},
        };
        constexpr FloatField<FurParams> WetFields[] = {
            {"wetDarken", &FurParams::WetDarken},
            {"wetDesaturate", &FurParams::WetDesaturate},
            {"wetRoughness", &FurParams::WetRoughness},
            {"wetGloss", &FurParams::WetGloss},
            {"wetLengthCollapse", &FurParams::WetLengthCollapse},
            {"wetThicken", &FurParams::WetThicken},
            {"wetClump", &FurParams::WetClump},
            {"wetSag", &FurParams::WetSag},
        };
        constexpr Container::Span<const FloatField<FurParams>> ParamFieldGroups[] = {
            StrandFields, ShadingFields, WetFields,
        };
        constexpr FloatField<FurRegion> RegionFields[] = {
            {"rootDarkness", &FurRegion::RootDarkness},
            {"tipBrightness", &FurRegion::TipBrightness},
            {"lengthScale", &FurRegion::LengthScale},
            {"thicknessScale", &FurRegion::ThicknessScale},
            {"wetSusceptibility", &FurRegion::WetSusceptibility},
            {"primaryShift", &FurRegion::PrimaryShift},
            {"secondaryShift", &FurRegion::SecondaryShift},
            {"primaryExponent", &FurRegion::PrimaryExponent},
            {"secondaryExponent", &FurRegion::SecondaryExponent},
        };

        AnsiString Indexed(const AnsiString& path, size_t index)
        {
            char digits[32] = {};
            std::to_chars(digits, digits + sizeof(digits), index);
            return path + "[" + digits + "]";
        }

        bool Fail(AnsiString& error, const AnsiString& path, const char* reason)
        {
            error = path + " は" + reason;
            return false;
        }

        // 先に同名のキーを検出し、値の上書きを防ぐ。未知のキーは各オブジェクトで拒否する。
        bool ReadObject(JsonValue object, const AnsiString& path, AnsiString& error, auto readMember)
        {
            if (!object.IsObject())
            {
                return Fail(error, path.empty() ? AnsiString("$") : path, "オブジェクトで指定してください。");
            }
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& key = object.GetMemberName(i);
                if (key.empty() || key.find('\0') != AnsiString::npos)
                {
                    return Fail(error, path.empty() ? AnsiString("$") : path, "空のキーや NUL を含むキーを使えません。");
                }
                const auto fieldPath = path.empty() ? key : path + "." + key;
                for (size_t j = 0; j < i; ++j)
                {
                    if (object.GetMemberName(j) == key)
                    {
                        return Fail(error, fieldPath, "重複しています。");
                    }
                }
                if (!readMember(key, object.GetMemberValue(i), fieldPath))
                {
                    return false;
                }
            }
            return true;
        }

        bool ReadFloat(JsonValue value, const AnsiString& path, float& out, AnsiString& error)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
            {
                return Fail(error, path, "float に収まる有限の数値で指定してください。");
            }
            out = static_cast<float>(number);
            if (number != 0.0 && out == 0.0f)
            {
                return Fail(error, path, "絶対値が小さすぎるため、float に変換すると 0 になります。");
            }
            return true;
        }

        bool ReadLayerCount(JsonValue value, const AnsiString& path, uint32_t& out, AnsiString& error)
        {
            const double number = value.AsNumber();
            if (!value.IsIntegerLiteral() || !std::isfinite(number) || number < 0 || number > UINT32_MAX)
            {
                return Fail(error, path, "符号なし整数で指定してください。");
            }
            out = value.AsUInt32();
            return true;
        }

        template <typename T, size_t N>
        bool ReadArray(JsonValue array, const AnsiString& path, T (&items)[N], uint32_t& count,
                       AnsiString& error, auto readItem)
        {
            if (!array.IsArray())
            {
                return Fail(error, path, "配列で指定してください。");
            }
            if (array.GetArraySize() > N)
            {
                return Fail(error, path, "要素数が上限を超えています。");
            }
            count = static_cast<uint32_t>(array.GetArraySize());
            for (uint32_t i = 0; i < count; ++i)
            {
                if (!readItem(array.GetArrayElement(i), Indexed(path, i), items[i], error))
                {
                    return false;
                }
            }
            return true;
        }

        bool ReadLevel(JsonValue object, const AnsiString& path, FurLodLevel& level, AnsiString& error)
        {
            return ReadObject(object, path, error, [&](const AnsiString& key, JsonValue value, const AnsiString& field)
            {
                if (key == "startDistanceMeters")
                {
                    return ReadFloat(value, field, level.StartDistanceMeters, error);
                }
                if (key == "layerCount")
                {
                    return ReadLayerCount(value, field, level.LayerCount, error);
                }
                return Fail(error, field, "未定義のキーです。");
            });
        }

        bool ReadRegion(JsonValue object, const AnsiString& path, FurRegion& region, AnsiString& error)
        {
            return ReadObject(object, path, error, [&](const AnsiString& key, JsonValue value, const AnsiString& field)
            {
                for (const auto& entry : RegionFields)
                {
                    if (key == entry.Key)
                    {
                        return ReadFloat(value, field, region.*entry.Member, error);
                    }
                }
                return Fail(error, field, "未定義のキーです。");
            });
        }

        bool ReadParams(JsonValue object, FurParams& params, AnsiString& error)
        {
            return ReadObject(object, "fur", error, [&](const AnsiString& key, JsonValue value, const AnsiString& field)
            {
                if (key == "layerCount")
                {
                    return ReadLayerCount(value, field, params.LayerCount, error);
                }
                if (key == "undercoatColor")
                {
                    if (!value.IsArray() || value.GetArraySize() != std::size(params.UndercoatColor))
                    {
                        return Fail(error, field, "数値を 3 個並べた配列で指定してください。");
                    }
                    for (size_t i = 0; i < value.GetArraySize(); ++i)
                    {
                        if (!ReadFloat(value.GetArrayElement(i), Indexed(field, i), params.UndercoatColor[i], error))
                        {
                            return false;
                        }
                    }
                    return true;
                }
                if (key == "lodLevels")
                {
                    return ReadArray(value, field, params.LodLevels, params.LodLevelCount, error, ReadLevel);
                }
                for (const auto fields : ParamFieldGroups)
                {
                    for (const auto& entry : fields)
                    {
                        if (key == entry.Key)
                        {
                            return ReadFloat(value, field, params.*entry.Member, error);
                        }
                    }
                }
                return Fail(error, field, "未定義のキーです。");
            });
        }

        bool ReadTextures(JsonValue object, FurMaterialDesc& desc, AnsiString& error)
        {
            return ReadObject(object, "textures", error, [&](const AnsiString& key, JsonValue value, const AnsiString& field)
            {
                for (size_t i = 0; i < std::size(TextureKeys); ++i)
                {
                    if (key != TextureKeys[i])
                    {
                        continue;
                    }
                    if (value.IsNull())
                    {
                        return true;
                    }
                    if (!value.IsString() || value.AsString().empty())
                    {
                        return Fail(error, field, "空でないパスまたは null で指定してください。");
                    }
                    if (value.AsString().find('\0') != AnsiString::npos)
                    {
                        return Fail(error, field, "パスに NUL を含められません。");
                    }
                    const auto path = AssetPath::Normalize(Container::AnsiStringView(value.AsString()));
                    if (!path.HasLogicalPath() || !IsValidTexturePath(path.GetLogicalPath()))
                    {
                        return Fail(error, field, "有効なテクスチャの論理パスではありません。");
                    }
                    desc.Textures[i].LogicalPath = path.GetLogicalPath();
                    return true;
                }
                return Fail(error, field, "未定義のキーです。");
            });
        }

        bool ValidateValues(const FurMaterialDesc& desc, AnsiString& error)
        {
            if (IsValidFurMaterialValues(desc))
            {
                return true;
            }

            // 失敗時だけ既定値に一項目ずつ反映し、描画側と同じ検査で範囲外のキーを特定する。
            constexpr const char* reason = "値が範囲外です（FurTypes.h の IsValidFurMaterialData）。";
            FurMaterialDesc probe;
            probe.Params.LayerCount = desc.Params.LayerCount;
            if (!IsValidFurMaterialValues(probe))
            {
                return Fail(error, "fur.layerCount", reason);
            }
            for (const auto fields : ParamFieldGroups)
            {
                for (const auto& field : fields)
                {
                    probe.Params.*field.Member = desc.Params.*field.Member;
                    if (!IsValidFurMaterialValues(probe))
                    {
                        return Fail(error, AnsiString("fur.") + field.Key, reason);
                    }
                }
            }
            for (size_t i = 0; i < std::size(desc.Params.UndercoatColor); ++i)
            {
                probe.Params.UndercoatColor[i] = desc.Params.UndercoatColor[i];
                if (!IsValidFurMaterialValues(probe))
                {
                    return Fail(error, Indexed("fur.undercoatColor", i), reason);
                }
            }
            if (desc.Params.LodLevelCount > std::size(desc.Params.LodLevels))
            {
                return Fail(error, "fur.lodLevels", "段数が上限を超えています。");
            }
            for (uint32_t i = 0; i < desc.Params.LodLevelCount; ++i)
            {
                auto& level = probe.Params.LodLevels[i];
                level.StartDistanceMeters = desc.Params.LodLevels[i].StartDistanceMeters;
                // 距離を調べる間は直前の殻数を引き継ぐ。最初の段では全体の殻数を使う。
                level.LayerCount = i == 0 ? probe.Params.LayerCount : probe.Params.LodLevels[i - 1].LayerCount;
                ++probe.Params.LodLevelCount;
                if (!IsValidFurMaterialValues(probe))
                {
                    return Fail(error, Indexed("fur.lodLevels", i) + ".startDistanceMeters", reason);
                }
                level.LayerCount = desc.Params.LodLevels[i].LayerCount;
                if (!IsValidFurMaterialValues(probe))
                {
                    return Fail(error, Indexed("fur.lodLevels", i) + ".layerCount", reason);
                }
            }
            if (desc.RegionCount > std::size(desc.Regions))
            {
                return Fail(error, "regions", "領域数が上限を超えています。");
            }
            for (uint32_t i = 0; i < desc.RegionCount; ++i)
            {
                ++probe.RegionCount;
                for (const auto& field : RegionFields)
                {
                    probe.Regions[i].*field.Member = desc.Regions[i].*field.Member;
                    if (!IsValidFurMaterialValues(probe))
                    {
                        return Fail(error, Indexed("regions", i) + "." + field.Key, reason);
                    }
                }
            }
            return Fail(error, "$", reason);
        }

        // float の最短表記から double を作り、直接拡張したときの余分な桁を抑える。
        double ShortNumber(float value)
        {
            char text[32];
            const auto written = std::to_chars(text, text + sizeof(text), value);
            if (written.ec == std::errc{})
            {
                double number = 0;
                const auto parsed = std::from_chars(text, written.ptr, number);
                // float の最大値は最短表記の方がわずかに大きくなるので、元の値を使う。
                if (parsed.ec == std::errc{} && parsed.ptr == written.ptr &&
                    std::abs(number) <= std::numeric_limits<float>::max() && static_cast<float>(number) == value)
                {
                    return number;
                }
            }
            return static_cast<double>(value);
        }

        void WriteFields(JsonWriter& writer, const auto& values, const auto& fields)
        {
            for (const auto& field : fields)
            {
                writer.WriteNumber(field.Key, ShortNumber(values.*field.Member));
            }
        }

        void WriteParams(JsonWriter& writer, const FurParams& params)
        {
            writer.BeginObject("fur");
            writer.WriteUInt64("layerCount", params.LayerCount);
            WriteFields(writer, params, StrandFields);
            writer.BeginArray("undercoatColor");
            for (float component : params.UndercoatColor)
            {
                writer.WriteNumberElement(ShortNumber(component));
            }
            writer.EndArray();
            WriteFields(writer, params, ShadingFields);
            writer.BeginArray("lodLevels");
            for (uint32_t i = 0; i < params.LodLevelCount; ++i)
            {
                const auto& level = params.LodLevels[i];
                writer.BeginObject();
                writer.WriteNumber("startDistanceMeters", ShortNumber(level.StartDistanceMeters));
                writer.WriteUInt64("layerCount", level.LayerCount);
                writer.EndObject();
            }
            writer.EndArray();
            WriteFields(writer, params, WetFields);
            writer.EndObject();
        }

        // 保存しないハッシュと未使用の段・領域は比較しない。
        bool SameValues(const FurMaterialDesc& a, const FurMaterialDesc& b)
        {
            const auto& x = a.Params;
            const auto& y = b.Params;
            if (x.LayerCount != y.LayerCount || x.LodLevelCount != y.LodLevelCount || a.RegionCount != b.RegionCount)
            {
                return false;
            }
            for (const auto fields : ParamFieldGroups)
            {
                for (const auto& field : fields)
                {
                    if (x.*field.Member != y.*field.Member)
                    {
                        return false;
                    }
                }
            }
            for (size_t i = 0; i < std::size(x.UndercoatColor); ++i)
            {
                if (x.UndercoatColor[i] != y.UndercoatColor[i])
                {
                    return false;
                }
            }
            for (uint32_t i = 0; i < x.LodLevelCount; ++i)
            {
                if (x.LodLevels[i].StartDistanceMeters != y.LodLevels[i].StartDistanceMeters ||
                    x.LodLevels[i].LayerCount != y.LodLevels[i].LayerCount)
                {
                    return false;
                }
            }
            for (uint32_t i = 0; i < a.RegionCount; ++i)
            {
                for (const auto& field : RegionFields)
                {
                    if (a.Regions[i].*field.Member != b.Regions[i].*field.Member)
                    {
                        return false;
                    }
                }
            }
            for (size_t i = 0; i < std::size(TextureKeys); ++i)
            {
                if (a.Textures[i].LogicalPath != b.Textures[i].LogicalPath)
                {
                    return false;
                }
            }
            return true;
        }
    }

    bool ParseFurMaterialJson(Container::Span<const uint8_t> utf8, FurMaterialDesc& out, AnsiString& outError)
    {
        out = FurMaterialDesc{};
        outError.clear();
        if (!utf8.data() || utf8.empty())
        {
            outError = "ファー材質の JSON が空です。";
            return false;
        }
        if (utf8.size() >= 3 && utf8[0] == 0xef && utf8[1] == 0xbb && utf8[2] == 0xbf)
        {
            utf8 = {utf8.data() + 3, utf8.size() - 3};
        }
        JsonDocument document;
        Container::String parseError;
        if (!JsonDocument::TryParseUtf8(utf8, document, &parseError))
        {
            outError = "ファー材質の JSON を解析できませんでした。" + parseError;
            return false;
        }

        FurMaterialDesc desc;
        const auto root = document.GetRoot();
        const bool read = ReadObject(root, "", outError, [&](const AnsiString& key, JsonValue value, const AnsiString& field)
        {
            if (key == "version")
            {
                if (!value.IsIntegerLiteral() || value.AsNumber() != 1)
                {
                    return Fail(outError, field, "整数の 1 を指定してください。");
                }
                return true;
            }
            if (key == "textures")
            {
                return ReadTextures(value, desc, outError);
            }
            if (key == "fur")
            {
                return ReadParams(value, desc.Params, outError);
            }
            if (key == "regions")
            {
                return ReadArray(value, field, desc.Regions, desc.RegionCount, outError, ReadRegion);
            }
            return Fail(outError, field, "未定義のキーです。");
        });
        if (!read)
        {
            return false;
        }
        for (const char* key : {"version", "textures", "fur"})
        {
            if (!root.HasMember(key))
            {
                return Fail(outError, key, "必須です。");
            }
        }
        if (!ValidateValues(desc, outError))
        {
            return false;
        }
        out = std::move(desc);
        return true;
    }

    bool WriteFurMaterialJson(const FurMaterialDesc& desc, Container::VariableArray<uint8_t>& outUtf8,
                              AnsiString& outError)
    {
        outUtf8.clear();
        outError.clear();
        if (!ValidateValues(desc, outError))
        {
            return false;
        }
        for (size_t i = 0; i < std::size(TextureKeys); ++i)
        {
            const auto& path = desc.Textures[i].LogicalPath;
            if (!path.empty() && !IsValidTexturePath(path))
            {
                return Fail(outError, AnsiString("textures.") + TextureKeys[i], "正規化済みの論理パスで指定してください。");
            }
        }

        JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteUInt64("version", 1);
        writer.BeginObject("textures");
        for (size_t i = 0; i < std::size(TextureKeys); ++i)
        {
            const auto& path = desc.Textures[i].LogicalPath;
            if (path.empty())
            {
                writer.WriteNull(TextureKeys[i]);
            }
            else
            {
                writer.WriteString(TextureKeys[i], "Assets/" + path);
            }
        }
        writer.EndObject();
        WriteParams(writer, desc.Params);
        writer.BeginArray("regions");
        for (uint32_t i = 0; i < desc.RegionCount; ++i)
        {
            writer.BeginObject();
            WriteFields(writer, desc.Regions[i], RegionFields);
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
        if (!writer.IsComplete())
        {
            outError = "ファー材質の JSON を書き出せませんでした。";
            return false;
        }

        const auto text = writer.ToString();
        Container::VariableArray<uint8_t> bytes(text.begin(), text.end());
        bytes.push_back('\n');
        FurMaterialDesc parsed;
        if (!ParseFurMaterialJson(bytes, parsed, outError))
        {
            return false;
        }
        if (!SameValues(desc, parsed))
        {
            outError = "書き出した JSON を読み直すとファー材質の値が変わります。";
            return false;
        }
        outUtf8 = std::move(bytes);
        return true;
    }
} // namespace NorvesLib::Core::Asset
