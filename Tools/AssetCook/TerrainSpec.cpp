// 地形スペックを解析し、参照入力を地形データへまとめる。
#include "TerrainSpec.h"
#include "TerrainLayers/TerrainSpecInput.h"
#include "Asset/CookedTextureFormat.h"
#include "Resource/GltfNativePath.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using TerrainSpecInput::CheckKeys;
        using TerrainSpecInput::DescribePath;
        using TerrainSpecInput::FailField;
        using TerrainSpecInput::HashFile;
        using TerrainSpecInput::ReadBinary;
        using TerrainSpecInput::ReadInteger;
        using TerrainSpecInput::ReadNumber;
        using TerrainSpecInput::ReadSpecPath;
        using TerrainSpecInput::ReadText;

        bool FailStage(const char* stage, const std::filesystem::path& path, const AnsiString& detail, AnsiString& error)
        {
            error = "地形の";
            error += stage;
            error += "段階、ファイル「";
            error += DescribePath(path);
            error += "」: ";
            error += detail;
            return false;
        }

        // JSON の解析位置は BOM を除いた先頭からのバイト数。行と文字は 1 から数える。
        AnsiString DescribeJsonError(Span<const uint8_t> bytes, const AnsiString& detail)
        {
            constexpr char Marker[] = " at position ";
            constexpr auto Fallback = "内容を UTF-8 の JSON として読めません。構文と文字コードを修正してください。";
            const size_t marker = detail.find(Marker);
            if (marker == AnsiString::npos)
            {
                return Fallback;
            }
            size_t position = 0;
            const auto parsed = std::from_chars(detail.data() + marker + (sizeof(Marker) - 1), detail.end(), position);
            if (parsed.ec != std::errc{} || parsed.ptr != detail.end() || position > bytes.size())
            {
                return Fallback;
            }

            size_t line = 1, column = 1;
            for (size_t i = 0; i < position; ++i)
            {
                if (bytes[i] == '\r' || bytes[i] == '\n')
                {
                    if (bytes[i] == '\r' && i + 1 < position && bytes[i + 1] == '\n')
                    {
                        ++i;
                    }
                    ++line;
                    column = 1;
                }
                else if ((bytes[i] & 0xc0) != 0x80)
                {
                    ++column;
                }
            }
            char location[80];
            std::snprintf(location, sizeof(location), "%zu 行 %zu 文字目", line, column);
            return AnsiString(location) + "の付近を JSON として読めません。構文を修正し、数は有限の値にしてください。";
        }

        bool RejectPresent(const JsonValue& object, const char* key, const std::filesystem::path& path,
                           const char* field, const char* guidance, AnsiString& error)
        {
            const JsonValue value = object.FindMember(key);
            return !value.IsValid() || FailField(path, field, value, guidance, error);
        }

        bool ParseHeightInput(const JsonValue& root, const std::filesystem::path& absoluteSpec,
                              std::filesystem::path& sourcePath, HeightImportDesc& import, AnsiString& outError)
        {
            const JsonValue source = root.FindMember("height_source");
            if (!source.IsObject())
            {
                return FailField(absoluteSpec, "height_source", source, "高さ入力をオブジェクトで指定してください。", outError);
            }
            const char* sourceKeys[] = {"path", "format", "width", "height", "endian", "exr_channel", "flip_z"};
            if (!CheckKeys(source, "height_source", sourceKeys, sizeof(sourceKeys) / sizeof(sourceKeys[0]), absoluteSpec, outError))
            {
                return false;
            }
            if (!ReadSpecPath(source.FindMember("path"), absoluteSpec, "height_source.path", sourcePath, outError))
            {
                return false;
            }

            AnsiString format;
            const JsonValue formatValue = source.FindMember("format");
            if (!ReadText(formatValue, absoluteSpec, "height_source.format", format, outError))
            {
                return false;
            }
            if (format == "png16")
            {
                import.Format = HeightSourceFormat::Png16;
            }
            else if (format == "png8")
            {
                import.Format = HeightSourceFormat::Png8;
            }
            else if (format == "raw16")
            {
                import.Format = HeightSourceFormat::Raw16;
            }
            else if (format == "raw32f")
            {
                import.Format = HeightSourceFormat::Raw32F;
            }
            else if (format == "exr")
            {
                import.Format = HeightSourceFormat::Exr;
            }
            else
            {
                return FailField(absoluteSpec, "height_source.format", formatValue,
                                 "png16・png8・raw16・raw32f・exr のいずれかを指定してください。", outError);
            }

            const bool bRaw = import.Format == HeightSourceFormat::Raw16 ||
                              import.Format == HeightSourceFormat::Raw32F;
            const bool bInteger = import.Format == HeightSourceFormat::Png16 ||
                                  import.Format == HeightSourceFormat::Png8 ||
                                  import.Format == HeightSourceFormat::Raw16;
            if (bRaw)
            {
                if (!ReadInteger(source.FindMember("width"), absoluteSpec, "height_source.width", 2, UINT32_MAX,
                                 import.RawWidth, "2 以上 4294967295 以下の整数を指定してください。", outError) ||
                    !ReadInteger(source.FindMember("height"), absoluteSpec, "height_source.height", 2, UINT32_MAX,
                                 import.RawHeight, "2 以上 4294967295 以下の整数を指定してください。", outError))
                {
                    return false;
                }
                const JsonValue endianValue = source.FindMember("endian");
                if (endianValue.IsValid())
                {
                    AnsiString endian;
                    if (!ReadText(endianValue, absoluteSpec, "height_source.endian", endian, outError))
                    {
                        return false;
                    }
                    if (endian != "little" && endian != "big")
                    {
                        return FailField(absoluteSpec, "height_source.endian", endianValue,
                                         "little または big を指定してください。", outError);
                    }
                    import.bRawBigEndian = endian == "big";
                }
            }
            else if (!RejectPresent(source, "width", absoluteSpec, "height_source.width",
                                    "width は raw16・raw32f だけに指定できます。削除してください。", outError) ||
                     !RejectPresent(source, "height", absoluteSpec, "height_source.height",
                                    "height は raw16・raw32f だけに指定できます。削除してください。", outError) ||
                     !RejectPresent(source, "endian", absoluteSpec, "height_source.endian",
                                    "endian は raw16・raw32f だけに指定できます。削除してください。", outError))
            {
                return false;
            }

            const JsonValue channel = source.FindMember("exr_channel");
            if (import.Format == HeightSourceFormat::Exr)
            {
                if (channel.IsValid() && !ReadText(channel, absoluteSpec, "height_source.exr_channel",
                                                    import.ExrChannel, outError))
                {
                    return false;
                }
            }
            else if (channel.IsValid())
            {
                return FailField(absoluteSpec, "height_source.exr_channel", channel,
                                 "exr_channel は exr だけに指定できます。削除してください。", outError);
            }
            const JsonValue flip = source.FindMember("flip_z");
            if (flip.IsValid())
            {
                if (!flip.IsBoolean())
                {
                    return FailField(absoluteSpec, "height_source.flip_z", flip, "true または false を指定してください。", outError);
                }
                import.bFlipZ = flip.AsBool();
            }

            const JsonValue mapping = root.FindMember("height_mapping");
            if (!mapping.IsValid() && bInteger)
            {
                return FailField(absoluteSpec, "height_mapping", mapping,
                                 "高さの単位は推測しません。min_m/max_m または scale_m/offset_m を指定してください。", outError);
            }
            if (mapping.IsValid())
            {
                if (!mapping.IsObject())
                {
                    return FailField(absoluteSpec, "height_mapping", mapping, "高さ写像をオブジェクトで指定してください。", outError);
                }
                const char* mappingKeys[] = {"min_m", "max_m", "scale_m", "offset_m", "scale", "offset"};
                if (!CheckKeys(mapping, "height_mapping", mappingKeys, sizeof(mappingKeys) / sizeof(mappingKeys[0]),
                               absoluteSpec, outError))
                {
                    return false;
                }
                if (bInteger)
                {
                    if (!RejectPresent(mapping, "scale", absoluteSpec, "height_mapping.scale",
                                       "整数入力には min_m/max_m または scale_m/offset_m を指定してください。", outError) ||
                        !RejectPresent(mapping, "offset", absoluteSpec, "height_mapping.offset",
                                       "整数入力には min_m/max_m または scale_m/offset_m を指定してください。", outError))
                    {
                        return false;
                    }
                    const JsonValue minimum = mapping.FindMember("min_m");
                    const JsonValue maximum = mapping.FindMember("max_m");
                    const JsonValue scale = mapping.FindMember("scale_m");
                    const JsonValue offset = mapping.FindMember("offset_m");
                    const bool bMinMax = minimum.IsValid() || maximum.IsValid();
                    const bool bScaleOffset = scale.IsValid() || offset.IsValid();
                    if (bMinMax && bScaleOffset)
                    {
                        return FailField(absoluteSpec, scale.IsValid() ? "height_mapping.scale_m" : "height_mapping.offset_m",
                                         scale.IsValid() ? scale : offset,
                                         "min_m/max_m と scale_m/offset_m は混在できません。一方の組だけを指定してください。", outError);
                    }
                    if (bMinMax)
                    {
                        double minM = 0.0;
                        double maxM = 0.0;
                        if (!ReadNumber(minimum, absoluteSpec, "height_mapping.min_m", minM, outError) ||
                            !ReadNumber(maximum, absoluteSpec, "height_mapping.max_m", maxM, outError))
                        {
                            return false;
                        }
                        if (maxM < minM)
                        {
                            return FailField(absoluteSpec, "height_mapping.max_m", maximum,
                                             "max_m は min_m 以上にしてください。", outError);
                        }
                        const double divisor = import.Format == HeightSourceFormat::Png8 ? 255.0 : 65535.0;
                        const double difference = maxM - minM;
                        import.Scale = std::isfinite(difference) ? difference / divisor : maxM / divisor - minM / divisor;
                        import.Offset = minM;
                    }
                    else if (bScaleOffset)
                    {
                        if (!ReadNumber(scale, absoluteSpec, "height_mapping.scale_m", import.Scale, outError) ||
                            (offset.IsValid() && !ReadNumber(offset, absoluteSpec, "height_mapping.offset_m", import.Offset, outError)))
                        {
                            return false;
                        }
                    }
                    else
                    {
                        return FailField(absoluteSpec, "height_mapping", mapping,
                                         "高さの単位は推測しません。min_m/max_m または scale_m/offset_m を指定してください。", outError);
                    }
                }
                else
                {
                    if (!RejectPresent(mapping, "min_m", absoluteSpec, "height_mapping.min_m",
                                       "浮動小数点入力には scale・offset を指定してください。", outError) ||
                        !RejectPresent(mapping, "max_m", absoluteSpec, "height_mapping.max_m",
                                       "浮動小数点入力には scale・offset を指定してください。", outError) ||
                        !RejectPresent(mapping, "scale_m", absoluteSpec, "height_mapping.scale_m",
                                       "浮動小数点入力には scale・offset を指定してください。", outError) ||
                        !RejectPresent(mapping, "offset_m", absoluteSpec, "height_mapping.offset_m",
                                       "浮動小数点入力には scale・offset を指定してください。", outError))
                    {
                        return false;
                    }
                    const JsonValue scale = mapping.FindMember("scale");
                    const JsonValue offset = mapping.FindMember("offset");
                    if ((scale.IsValid() && !ReadNumber(scale, absoluteSpec, "height_mapping.scale", import.Scale, outError)) ||
                        (offset.IsValid() && !ReadNumber(offset, absoluteSpec, "height_mapping.offset", import.Offset, outError)))
                    {
                        return false;
                    }
                }
            }

            return true;
        }
    } // namespace

    bool ParseTerrainSpec(Span<const uint8_t> specBytes, const std::filesystem::path& specPath,
                          TerrainSpec& outSpec, AnsiString& outError)
    {
        outError.clear();
        std::error_code pathError;
        if (specPath.empty() || !Core::Gltf::IsValidNativeSourcePath(specPath))
        {
            return FailField(specPath, "$", {}, "有効なスペックファイルのパスを指定してください。", outError);
        }
        const auto absoluteSpec = std::filesystem::absolute(specPath, pathError).lexically_normal();
        if (pathError)
        {
            return FailField(specPath, "$", {}, "スペックのパスを絶対パスにできません。パスを確認してください。", outError);
        }
        if (specBytes.size() >= 3 && specBytes[0] == 0xef && specBytes[1] == 0xbb && specBytes[2] == 0xbf)
        {
            specBytes = {specBytes.data() + 3, specBytes.size() - 3};
        }

        Core::JsonDocument document;
        Core::Container::String detail;
        if (!Core::JsonDocument::TryParseUtf8(specBytes, document, &detail))
        {
            outError = "地形スペック「" + DescribePath(absoluteSpec) + "」の " + DescribeJsonError(specBytes, detail);
            return false;
        }
        const JsonValue root = document.GetRoot();
        if (!root.IsObject())
        {
            return FailField(absoluteSpec, "$", root, "ルートをオブジェクトにしてください。", outError);
        }
        TerrainLayerRegistrations registrations;
        if (!AppendTerrainLayerRegistrations(registrations, outError))
        {
            return false;
        }
        VariableArray<const char*> rootKeys = {"version", "height_source", "height_mapping", "cell_size_m", "tile_cells",
                                              "fit", "require_bit_depth", "smooth", "seed", "outer_ring"};
        for (const auto* registration : registrations)
        {
            if (!registration || !registration->SpecKey)
            {
                continue;
            }
            const char* key = registration->SpecKey;
            const auto matches = [key](const char* existing)
            {
                return std::strcmp(existing, key) == 0;
            };
            if (std::none_of(rootKeys.begin(), rootKeys.end(), matches))
            {
                rootKeys.push_back(key);
            }
        }
        if (!CheckKeys(root, "", rootKeys.data(), rootKeys.size(), absoluteSpec, outError))
        {
            return false;
        }

        uint32_t version = 0;
        if (!ReadInteger(root.FindMember("version"), absoluteSpec, "version", 1, 1, version,
                         "整数 1 を指定してください。", outError))
        {
            return false;
        }

        TerrainSpec candidate;
        candidate.SpecPath = absoluteSpec;
        if (!ParseHeightInput(root, absoluteSpec, candidate.HeightSourcePath, candidate.Import, outError))
        {
            return false;
        }

        const JsonValue cellSize = root.FindMember("cell_size_m");
        if (!ReadNumber(cellSize, absoluteSpec, "cell_size_m", candidate.CellSizeM, outError))
        {
            return false;
        }
        if (candidate.CellSizeM <= 0)
        {
            return FailField(absoluteSpec, "cell_size_m", cellSize, "有限で正の数値を指定してください。", outError);
        }
        candidate.Import.CellSizeM = candidate.CellSizeM;

        const JsonValue tile = root.FindMember("tile_cells");
        if (tile.IsValid())
        {
            if (!ReadInteger(tile, absoluteSpec, "tile_cells", 8, 1024, candidate.TileCells,
                             "8 以上 1024 以下の 2 の冪の整数を指定してください。", outError))
            {
                return false;
            }
            if ((candidate.TileCells & (candidate.TileCells - 1)) != 0)
            {
                return FailField(absoluteSpec, "tile_cells", tile, "8 以上 1024 以下の 2 の冪の整数を指定してください。", outError);
            }
        }
        candidate.Import.TileCells = candidate.TileCells;

        const JsonValue fit = root.FindMember("fit");
        if (fit.IsValid())
        {
            AnsiString mode;
            if (!ReadText(fit, absoluteSpec, "fit", mode, outError))
            {
                return false;
            }
            if (mode == "error")
            {
                candidate.Import.Fit = HeightFitMode::Error;
            }
            else if (mode == "crop")
            {
                candidate.Import.Fit = HeightFitMode::Crop;
            }
            else if (mode == "resample")
            {
                candidate.Import.Fit = HeightFitMode::Resample;
            }
            else
            {
                return FailField(absoluteSpec, "fit", fit, "error・crop・resample のいずれかを指定してください。", outError);
            }
        }

        const JsonValue bitDepth = root.FindMember("require_bit_depth");
        if (bitDepth.IsValid())
        {
            uint32_t bits = 0;
            if (!ReadInteger(bitDepth, absoluteSpec, "require_bit_depth", 8, 16, bits,
                             "整数 8 または 16 を指定してください。", outError))
            {
                return false;
            }
            if (bits != 8 && bits != 16)
            {
                return FailField(absoluteSpec, "require_bit_depth", bitDepth, "整数 8 または 16 を指定してください。", outError);
            }
            candidate.Import.RequireBitDepth = bits == 16 ? 16 : 0;
        }

        const JsonValue smooth = root.FindMember("smooth");
        if (smooth.IsValid())
        {
            if (!ReadNumber(smooth, absoluteSpec, "smooth", candidate.Import.SmoothSigmaM, outError))
            {
                return false;
            }
            if (candidate.Import.SmoothSigmaM < 0)
            {
                return FailField(absoluteSpec, "smooth", smooth, "有限で 0 以上の数値をメートル単位で指定してください。", outError);
            }
        }

        const JsonValue seed = root.FindMember("seed");
        if (seed.IsValid())
        {
            uint32_t seedValue = 0;
            if (!ReadInteger(seed, absoluteSpec, "seed", 0, UINT32_MAX, seedValue,
                             "0 以上 4294967295 以下の整数を指定してください。", outError))
            {
                return false;
            }
            candidate.Seed = seedValue;
        }

        const JsonValue outer = root.FindMember("outer_ring");
        if (outer.IsValid())
        {
            if (!outer.IsObject())
            {
                return FailField(absoluteSpec, "outer_ring", outer, "外周をオブジェクトで指定してください。", outError);
            }
            const char* keys[] = {"height_source", "height_mapping", "cell_size_m", "width_m", "blend_m"};
            if (!CheckKeys(outer, "outer_ring", keys, sizeof(keys) / sizeof(keys[0]), absoluteSpec, outError))
            {
                return false;
            }
            auto& ring = candidate.OuterRing;
            AnsiString detail;
            if (!ParseHeightInput(outer, absoluteSpec, ring.HeightSourcePath, ring.Import, detail))
            {
                outError = "outer_ring: ";
                outError += detail;
                return false;
            }
            const auto outerCell = outer.FindMember("cell_size_m");
            const auto blend = outer.FindMember("blend_m");
            if ((outerCell.IsValid() && !ReadNumber(outerCell, absoluteSpec, "outer_ring.cell_size_m", ring.CellSizeM, outError)) ||
                !ReadNumber(outer.FindMember("width_m"), absoluteSpec, "outer_ring.width_m", ring.WidthM, outError) ||
                (blend.IsValid() && !ReadNumber(blend, absoluteSpec, "outer_ring.blend_m", ring.BlendM, outError)))
            {
                return false;
            }
            const double ratio = ring.CellSizeM / candidate.CellSizeM;
            const double widthCells = ring.WidthM / ring.CellSizeM;
            if (ring.CellSizeM < 8.0 || ring.CellSizeM > 32.0 || !std::isfinite(ratio) ||
                std::round(ratio) < 1.0 || std::abs(ratio - std::round(ratio)) > 1e-6 * std::round(ratio))
            {
                return FailField(absoluteSpec, "outer_ring.cell_size_m", outerCell,
                                 "8..32 m かつ近景の cell_size_m の整数倍（相対許容 1e-6）にしてください。", outError);
            }
            if (ring.WidthM <= 0.0 || !std::isfinite(widthCells) || std::round(widthCells) < 1.0 ||
                std::abs(widthCells - std::round(widthCells)) > 1e-6 * std::round(widthCells))
            {
                return FailField(absoluteSpec, "outer_ring.width_m", outer.FindMember("width_m"),
                                 "正で外周の cell_size_m の整数倍にしてください。", outError);
            }
            if (ring.BlendM < 0.0 || ring.BlendM > ring.WidthM)
            {
                return FailField(absoluteSpec, "outer_ring.blend_m", blend,
                                 "0 以上 width_m 以下にしてください。省略時は 256 m です。", outError);
            }
            candidate.bHasOuterRing = true;
        }
        if (!CreateTerrainLayers(registrations, root, absoluteSpec, candidate.CellSizeM, candidate.TileCells, candidate.Layers, outError))
        {
            return false;
        }
        outSpec = std::move(candidate);
        return true;
    }

    bool CookTerrainSpecFile(const std::filesystem::path& specPath, TerrainSpecCookResult& outResult, AnsiString& outError,
                             VariableArray<double>* outGrassDensity)
    {
        outError.clear();
        std::error_code pathError;
        if (specPath.empty() || !Core::Gltf::IsValidNativeSourcePath(specPath))
        {
            return FailStage("スペック読み込み", specPath, "有効なスペックファイルのパスを指定してください。", outError);
        }
        const auto absoluteSpec = std::filesystem::absolute(specPath, pathError).lexically_normal();
        if (pathError)
        {
            return FailStage("スペック読み込み", specPath, "絶対パスにできません。パスを確認してください。", outError);
        }

        VariableArray<uint8_t> specBytes;
        AnsiString detail;
        if (!ReadBinary(absoluteSpec, specBytes, detail))
        {
            return FailStage("スペック読み込み", absoluteSpec, detail, outError);
        }

        TerrainSpecCookResult candidate;
        if (!ParseTerrainSpec({specBytes.data(), specBytes.size()}, absoluteSpec, candidate.Spec, detail))
        {
            return FailStage("スペック解析", absoluteSpec, detail, outError);
        }
        VariableArray<uint8_t> heightBytes;
        if (!ReadBinary(candidate.Spec.HeightSourcePath, heightBytes, detail))
        {
            return FailStage("高さ入力の読み込み", candidate.Spec.HeightSourcePath, detail, outError);
        }
        HeightImportResult imported;
        if (!ImportHeightfield({heightBytes.data(), heightBytes.size()}, candidate.Spec.Import, imported, detail))
        {
            return FailStage("高さ入力の取り込み", candidate.Spec.HeightSourcePath, detail, outError);
        }
        candidate.SourceHash = Core::Asset::CookedTextureFormatV0::Fnv1a64OffsetBasis;
        HashFile(candidate.SourceHash, {specBytes.data(), specBytes.size()});
        HashFile(candidate.SourceHash, {heightBytes.data(), heightBytes.size()});
        candidate.InputFiles.push_back(candidate.Spec.SpecPath);
        candidate.InputFiles.push_back(candidate.Spec.HeightSourcePath);

        TerrainBuildSettings settings{candidate.Spec.CellSizeM, candidate.Spec.TileCells};
        TerrainOuterRingInput outerInput;
        HeightImportResult outerImported;
        if (candidate.Spec.bHasOuterRing)
        {
            const auto& outer = candidate.Spec.OuterRing;
            VariableArray<uint8_t> outerBytes;
            if (!ReadBinary(outer.HeightSourcePath, outerBytes, detail))
            {
                return FailStage("外周入力の読み込み", outer.HeightSourcePath, detail, outError);
            }
            HeightImportDesc outerImport = outer.Import;
            outerImport.bKeepSourceSize = true;
            if (!ImportHeightfield({outerBytes.data(), outerBytes.size()}, outerImport, outerImported, detail))
            {
                return FailStage("外周入力の取り込み", outer.HeightSourcePath, detail, outError);
            }
            HashFile(candidate.SourceHash, {outerBytes.data(), outerBytes.size()});
            candidate.InputFiles.push_back(outer.HeightSourcePath);
            outerInput.Grid = std::move(outerImported.Grid);
            outerInput.CellSizeM = outer.CellSizeM;
            outerInput.WidthM = outer.WidthM;
            outerInput.BlendM = outer.BlendM;
            settings.OuterRing = &outerInput;
        }
        candidate.SourceWidth = imported.SourceWidth;
        candidate.SourceHeight = imported.SourceHeight;
        candidate.SourceBitDepth = imported.SourceBitDepth;
        candidate.Warnings = std::move(imported.Warnings);
        for (auto& warning : outerImported.Warnings)
        {
            AnsiString text = "outer_ring: ";
            text += warning;
            candidate.Warnings.push_back(std::move(text));
        }

        TerrainLayerGrid grid;
        if (!grid.Initialize(std::move(imported.Grid), settings.CellSizeM, detail))
        {
            return FailStage("格子の初期化", absoluteSpec, detail, outError);
        }
        settings.Layers = candidate.Spec.Layers;
        TerrainLayerInputReader inputs(candidate.SourceHash, candidate.InputFiles);
        const auto seed = static_cast<uint32_t>(candidate.Spec.Seed);
        TerrainLayerComputeContext context{grid, seed, candidate.Spec.Import.bFlipZ, inputs, candidate.Warnings,
                                           candidate.ProtectionRegionList, settings.SurfaceHoles};
        if (!RunTerrainLayerStages(settings.Layers, context, detail))
        {
            return FailStage("層の計算", absoluteSpec, detail, outError);
        }
        if (!BuildCookedTerrain(grid.GetHeights(), settings, candidate.Build, detail))
        {
            return FailStage("書き出し", absoluteSpec, detail, outError);
        }

        // 各層が持つ全体格子の配列は、タイルの書き出しが終われば不要になる。
        candidate.Spec.Layers.clear();
        if (outGrassDensity)
        {
            const auto density = grid.GetField(TerrainGridField::GrassDensity);
            outGrassDensity->assign(density.begin(), density.end());
        }
        outResult = std::move(candidate);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
