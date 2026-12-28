#include "PackSpec.h"
#include "AssetCookLegacyOptions.h"
#include "AssetCookOutput.h"
#include "CookOutputPaths.h"
#include "TextureAssetSetCook.h"
#include "Container/Map.h"
#include "Text/JsonDocument.h"
#include "Text/UnicodeText.h"
#include "Text/Utf8.h"
#include <cmath>
#include <cstdio>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace Paths = Detail::CookOutputPaths;
        using Core::JsonValue;
        using Core::Container::Map;
        using Text = Core::Container::AnsiString;

        Text Location(const char* name, size_t index)
        {
            char field[48];
            std::snprintf(field, sizeof(field), "%s[%zu]", name, index);
            return field;
        }

        bool Utf8(const Core::Container::String& value, Text& out)
        {
            bool bPrintable = true;
            out.clear();
            return Core::TextDetail::ForEachUnicodeScalar<Core::Container::String::value_type>(
                {value.data(), value.size()}, [&](uint32_t scalar)
                {
                    bPrintable &= scalar >= 32;
                    Core::AppendUtf8(out, scalar);
                }) && bPrintable && !out.empty();
        }

        // 種別に応じて読み取った欄を取り除き、最後に残った欄を報告する。
        struct Fields
        {
            Text Prefix;
            Text& Error;
            Map<Text, JsonValue> Values;

            bool Fail(const Text& key, const Text& reason) const
            {
                Error = Prefix;
                if (!key.empty())
                {
                    Error += Prefix.empty() ? "" : ".";
                    Error += key;
                }
                Error += " ";
                Error += reason;
                return false;
            }

            bool Load(JsonValue object)
            {
                if (!object.IsObject())
                {
                    return Fail("", "オブジェクトを指定してください。");
                }
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    Text key;
                    if (!Utf8(object.GetMemberName(i), key))
                    {
                        return Fail("", "項目名が不正です。");
                    }
                    if (!Values.emplace(key, object.GetMemberValue(i)).second)
                    {
                        return Fail(key, "項目が重複しています。");
                    }
                }
                return true;
            }

            JsonValue Take(const char* key)
            {
                const auto it = Values.find(key);
                if (it == Values.end())
                {
                    return {};
                }
                const auto value = it->second;
                Values.erase(it);
                return value;
            }

            bool Finish() const
            {
                return Values.empty() || Fail(Values.begin()->first, "ここでは指定できない項目です。");
            }

            bool String(const char* key, Text& out, bool bRequired = false)
            {
                const auto value = Take(key);
                if (!value.IsValid() && !bRequired)
                {
                    return true;
                }
                return (value.IsString() && Utf8(value.AsString(), out)) ||
                       Fail(key, "空でない文字列を指定してください。");
            }

            bool Path(const char* key, const fs::path& root, fs::path& out, bool bRequired = false)
            {
                Text value, reason;
                return String(key, value, bRequired) &&
                       (value.empty() || Detail::ResolveTextureCliPath(fs::u8path(value.begin(), value.end()),
                                                                       root, out, reason) ||
                        Fail(key, "ファイルのパスが不正です。"));
            }

            bool Boolean(const char* key, bool& out)
            {
                const auto value = Take(key);
                out = value.AsBool();
                return !value.IsValid() || value.IsBoolean() || Fail(key, "true か false を指定してください。");
            }

            bool Count(const char* key, uint32_t maximum, uint32_t& out)
            {
                const auto value = Take(key);
                if (value.IsValid() && (!value.IsIntegerLiteral() || value.AsNumber() < 0 || value.AsNumber() > maximum))
                {
                    return Fail(key, "整数の範囲が不正です。");
                }
                out = value.AsUInt32();
                return true;
            }
        };

        bool TextureFields(Fields& fields, const fs::path& root, SingleAssetCookRequest& request)
        {
            if (!fields.String("usage", request.Usage) || !fields.String("quality", request.Quality) ||
                !fields.Boolean("flip_normal_y", request.bFlipNormalY) ||
                !fields.Boolean("require_16bit", request.bRequire16Bit))
            {
                return false;
            }
            const auto range = fields.Take("height_range");
            if (range.IsValid())
            {
                if (!range.IsArray() || range.GetArraySize() != 2 || !range.GetArrayElement(0).IsNumber() ||
                    !range.GetArrayElement(1).IsNumber())
                {
                    return fields.Fail("height_range", "[最小値, 最大値] を指定してください。");
                }
                request.bHasHeightRange = true;
                request.HeightRangeMin = static_cast<float>(range.GetArrayElement(0).AsNumber());
                request.HeightRangeMax = static_cast<float>(range.GetArrayElement(1).AsNumber());
            }
            const auto orm = fields.Take("orm_sources");
            if (orm.IsValid())
            {
                if (request.Usage != "orm" || !request.InputPath.empty() || !orm.GetObjectSize())
                {
                    return fields.Fail("orm_sources", "usage が orm のときに source_path の代わりに元画像を指定してください。");
                }
                Fields sources{fields.Prefix + ".orm_sources", fields.Error};
                if (!sources.Load(orm) || !sources.Path("ao", root, request.OrmAoPath) ||
                    !sources.Path("roughness", root, request.OrmRoughnessPath) ||
                    !sources.Path("metallic", root, request.OrmMetallicPath) ||
                    !sources.Path("occlusion", root, request.OrmOcclusionPath) || !sources.Finish())
                {
                    return false;
                }
            }
            TextureUsage usage{};
            if (!request.Usage.empty() && !ParseTextureUsage(request.Usage, usage))
            {
                return fields.Fail("usage", "テクスチャの用途が不正です。");
            }
            if (!request.Quality.empty() && (request.Usage.empty() ||
                (request.Quality != "fast" && request.Quality != "normal" && request.Quality != "best")))
            {
                return fields.Fail("quality", "usage と一緒に fast、normal、best のいずれかを指定してください。");
            }
            if (request.bFlipNormalY && usage != TextureUsage::Normal)
            {
                return fields.Fail("flip_normal_y", "usage が normal のときだけ有効にできます。");
            }
            if (request.bRequire16Bit && usage != TextureUsage::Height16 && usage != TextureUsage::Rg16)
            {
                return fields.Fail("require_16bit", "usage が height16 または rg16 のときだけ有効にできます。");
            }
            if (request.bHasHeightRange && (usage != TextureUsage::Height16 ||
                !std::isfinite(request.HeightRangeMin) || !std::isfinite(request.HeightRangeMax) ||
                request.HeightRangeMin >= request.HeightRangeMax))
            {
                return fields.Fail("height_range", "usage が height16 のときに、有限の最小値とそれより大きい有限の最大値を指定してください。");
            }
            if (request.Usage.empty())
            {
                return true;
            }
            TextureFormatOverride format = TextureFormatOverride::Default;
            if (request.Format.empty() || ParseTextureFormatOverride(request.Format, format))
            {
                request.Format = GetTextureUsageManifestFormat(usage, format);
                if (request.Format.empty())
                {
                    return fields.Fail("format", "用途と形式が一致しません。");
                }
            }
            return true;
        }

        bool ImportFields(Fields& fields, const fs::path& root, SingleAssetCookRequest& request)
        {
            Text sidecar, textures, external;
            if (!fields.Path("import_settings", root, request.ImportSettingsOverridePath) ||
                !fields.String("sidecar", sidecar))
            {
                return false;
            }
            request.bNoSidecar = sidecar == "none";
            request.bRequireSidecar = sidecar == "required";
            if (!sidecar.empty() && !request.bNoSidecar && !request.bRequireSidecar)
            {
                return fields.Fail("sidecar", "required か none を指定してください。");
            }
            if (request.bNoSidecar && !request.ImportSettingsOverridePath.empty())
            {
                return fields.Fail("sidecar", "none と import_settings は併用できません。");
            }
            if (request.Kind == "audio")
            {
                return true;
            }
            if (!fields.String("generate", request.Generate) ||
                !fields.Count("fallback_min_triangles", 1000000, request.FallbackMinTriangles) ||
                !fields.Count("dag_root_max_clusters", 1000, request.DagRootMaxClusters) ||
                !fields.String("model_textures", textures) || !fields.String("model_external_images", external))
            {
                return false;
            }
            request.bUncompressedModelTextures = textures == "rgba8";
            request.bReferenceExternalModelImages = external == "reference";
            return (textures.empty() || request.bUncompressedModelTextures ||
                    fields.Fail("model_textures", "rgba8 を指定してください。")) &&
                   (external.empty() || request.bReferenceExternalModelImages ||
                    fields.Fail("model_external_images", "reference を指定してください。"));
        }

        bool ReadCompression(const Fields& fields, const Text& key, JsonValue value, PackCompression& out)
        {
            Text name;
            if (!value.IsString() || !Utf8(value.AsString(), name) || (name != "none" && name != "zstd"))
            {
                return fields.Fail(key, "none か zstd を指定してください。");
            }
            out = name == "none" ? PackCompression::None : PackCompression::Zstd;
            return true;
        }

        bool ReadGeneratedCompression(Fields& fields, PackAsset& asset)
        {
            const auto value = fields.Take("generated_compression");
            if (!value.IsValid())
            {
                return true;
            }
            Fields generated{fields.Prefix + ".generated_compression", fields.Error};
            if (!generated.Load(value))
            {
                return false;
            }
            for (const auto& [name, method] : generated.Values)
            {
                if (!ReadCompression(generated, name, method, asset.GeneratedCompression[name]))
                {
                    return false;
                }
            }
            return true;
        }

        bool ReadAsset(Fields& fields, const fs::path& root, PackAsset& asset)
        {
            auto& request = asset.Request;
            if (!fields.String("kind", request.Kind, true) || !fields.String("logical_path", request.LogicalPath, true) ||
                !fields.String("entry_name", request.EntryName, true) || !fields.String("variant", request.Variant) ||
                !fields.String("entry_type", request.EntryTypeText) || !fields.String("format", request.Format))
            {
                return false;
            }
            if (request.Kind != "raw" && request.Kind != "texture" && request.Kind != "model" && request.Kind != "audio")
            {
                return fields.Fail("kind", "raw、texture、model、audio のいずれかを指定してください。");
            }
            const auto compression = fields.Take("compression");
            if ((compression.IsValid() && !ReadCompression(fields, "compression", compression, asset.Compression)) ||
                (request.Kind == "model" && !ReadGeneratedCompression(fields, asset)))
            {
                return false;
            }
            const bool bSeparate = request.Kind == "texture" && fields.Values.contains("orm_sources");
            if (!fields.Path("source_path", root, request.InputPath, !bSeparate) ||
                (request.Kind == "texture" && !TextureFields(fields, root, request)) ||
                ((request.Kind == "model" || request.Kind == "audio") && !ImportFields(fields, root, request)) ||
                !fields.Finish())
            {
                return false;
            }
            std::string reason, type;
            Core::Asset::AssetPackageFourCC code;
            if (!Detail::NormalizeSkeletalManifestPath(request.LogicalPath, request.LogicalPath, reason))
            {
                return fields.Fail("logical_path", "印字可能な ASCII の相対パスを指定してください。");
            }
            if (!Detail::NormalizeSkeletalManifestPath(request.EntryName, request.EntryName, reason))
            {
                return fields.Fail("entry_name", "印字可能な ASCII の相対パスを指定してください。");
            }
            if (!Detail::ValidateSkeletalAsciiField(request.Variant, reason))
            {
                return fields.Fail("variant", "印字可能な ASCII で指定してください。");
            }
            if (!Detail::ValidateSkeletalAsciiField(request.Format, reason))
            {
                return fields.Fail("format", "形式を指定してください。");
            }
            const char* expected = "Raw";
            if (request.Kind == "texture")
            {
                expected = "Tex0";
            }
            else if (request.Kind == "model")
            {
                expected = IsSupportedSkeletalCookFormat(request.Format) ? "Skl0" : "Msh0";
            }
            else if (request.Kind == "audio")
            {
                expected = Core::Container::AnsiStringView(request.Format).find("nvaud.v1.") == 0 ? "Aud1" : "Aud0";
            }
            if (request.EntryTypeText.empty())
            {
                request.EntryTypeText = expected;
            }
            if ((request.Kind != "raw" && request.EntryTypeText != expected) ||
                !Detail::ParseEntryType(Detail::ToStdString(request.EntryTypeText), code, type, reason))
            {
                return fields.Fail("entry_type", "エントリの種別が不正か、形式と一致しません。");
            }
            request.EntryTypeText = type;
            if (!Detail::ValidateCookOptions(Detail::MakeLegacyCookOptions(request), reason))
            {
                return fields.Fail("format", Text("種別、形式、取り込み設定の組み合わせが不正です。 ") + reason.c_str());
            }
            return true;
        }

        bool ReadPacks(JsonValue packs, const fs::path& runtime, PackSpec& spec, Map<Text, size_t>& indices, Text& error)
        {
            if (!packs.IsArray() || !packs.GetArraySize())
            {
                error = "packs にパックを 1 件以上指定してください。";
                return false;
            }
            Core::Container::Set<Text> names;
            for (size_t i = 0; i < packs.GetArraySize(); ++i)
            {
                Fields fields{Location("packs", i), error};
                PackDefinition pack;
                if (!fields.Load(packs.GetArrayElement(i)) || !fields.String("name", pack.Name, true) ||
                    !fields.String("unit", pack.Unit, true) || !fields.Finish())
                {
                    return false;
                }
                if (!Paths::SafeOutputName(pack.Name))
                {
                    return fields.Fail("name", "出力先の名前に使えません。");
                }
                if (std::none_of(std::begin(PackUnits), std::end(PackUnits), [&](const char* unit)
                    {
                        return pack.Unit == unit;
                    }))
                {
                    return fields.Fail("unit", "パックの単位が不正です。");
                }
                Text folded = pack.Name;
                for (auto& c : folded)
                {
                    if (c >= 'A' && c <= 'Z')
                    {
                        c += 'a' - 'A';
                    }
                }
                if (!names.insert(folded).second)
                {
                    return fields.Fail("name", "パック名が重複しています。");
                }
                indices.emplace(pack.Name, i);
                std::string reason;
                const auto target = runtime / pack.Unit.c_str() / (pack.Name + ".nvpkg").c_str();
                if (!Detail::MakeSkeletalCookedPackageManifestPath(target, runtime, pack.RelativePath, reason))
                {
                    return fields.Fail("name", "マニフェストから参照できないパスです。");
                }
                spec.Packs.push_back(std::move(pack));
            }
            return true;
        }
    } // namespace

    Text PackAssetKey(const Text& logicalPath, const Text& kind, const Text& variant)
    {
        // 各欄に改行は使えないため、区切り文字と値が重ならない。
        return logicalPath + "\n" + kind + "\n" + variant;
    }

    bool ReadPackSpec(const fs::path& path, const fs::path& sourceRoot, const fs::path& manifest,
                      PackSpec& spec, Text& error)
    {
        Core::Container::VariableArray<uint8_t> bytes;
        std::string reason;
        if (!Detail::ReadSkeletalBinaryFile(path, bytes, reason) || bytes.empty())
        {
            error = "--pack-spec のファイルを読み込めないか、空です。";
            return false;
        }
        const size_t bom = bytes.size() >= 3 && !std::memcmp(bytes.data(), "\xef\xbb\xbf", 3) ? 3 : 0;
        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8({bytes.data() + bom, bytes.size() - bom}, document))
        {
            error = "--pack-spec に UTF-8 の JSON を指定してください。";
            return false;
        }
        Fields root{"", error};
        if (!root.Load(document.GetRoot()))
        {
            return false;
        }
        const auto version = root.Take("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1)
        {
            return root.Fail("version", "1 を指定してください。");
        }
        Map<Text, size_t> indices;
        Text variant = "default";
        const auto assets = root.Take("assets");
        if (!root.String("default_variant", variant) ||
            !ReadPacks(root.Take("packs"), manifest.parent_path(), spec, indices, error) || !root.Finish())
        {
            return false;
        }
        if (!Detail::ValidateSkeletalAsciiField(variant, reason))
        {
            return root.Fail("default_variant", "印字可能な ASCII で指定してください。");
        }
        if (!assets.IsArray() || !assets.GetArraySize())
        {
            return root.Fail("assets", "資産を 1 件以上指定してください。");
        }
        for (size_t i = 0; i < assets.GetArraySize(); ++i)
        {
            Fields fields{Location("assets", i), error};
            Text name;
            if (!fields.Load(assets.GetArrayElement(i)) || !fields.String("pack", name, true))
            {
                return false;
            }
            const auto found = indices.find(name);
            if (found == indices.end())
            {
                return fields.Fail("pack", "packs に宣言のないパックです。");
            }
            auto& pack = spec.Packs[found->second];
            auto& asset = pack.Assets.emplace_back();
            asset.Location = fields.Prefix;
            auto& request = asset.Request;
            request.Variant = variant;
            request.ManifestPath = manifest;
            request.PackagePath = manifest.parent_path() / pack.RelativePath.c_str();
            if (!ReadAsset(fields, sourceRoot, asset))
            {
                return false;
            }
            if (!spec.AssetKeys.insert(PackAssetKey(request.LogicalPath, request.Kind, request.Variant)).second)
            {
                return fields.Fail("logical_path", "論理パス、種別、variant が同じ資産が重複しています。");
            }
            if (!pack.EntryKeys.insert(request.EntryName + "\n" + request.EntryTypeText).second)
            {
                return fields.Fail("entry_name", "同じパックに同名、同種のエントリがあります。");
            }
        }
        for (size_t i = 0; i < spec.Packs.size(); ++i)
        {
            if (spec.Packs[i].Assets.empty())
            {
                return root.Fail(Location("packs", i), "資産が 1 件も割り当てられていません。");
            }
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
