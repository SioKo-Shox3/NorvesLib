#include "AssetCookLegacyOptions.h"
#include "AssetCookOutput.h"
#include "CookedTerrainQuery.h"
#include "FluidLiquidCli.h"
#include "GrassFieldCooker.h"
#include "NavCooker.h"
#include "MeshCooker.h"
#include "PackSpecCook.h"
#include "PackVerify.h"
#include "RigRetargetCook.h"
#include "RigSplitFileCook.h"
#include "SingleAssetCook.h"
#include "SkeletalRoleFileCli.h"
#include "TextureAssetSetCook.h"
#include "TextureCooker.h"
#include "VfxEffectCookCli.h"
#include "ShaderBakeCli.h"
#include "DfgLutBakeCli.h"
#include "FluidFlipbookCli.h"
#include "TerrainCliffDetail.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace
{
    using namespace NorvesLib::Tools::AssetCook::Detail;
    bool ReadNextValue(int argc, char **argv, int &index, std::string &outValue, std::string &error)
    {
        if (index + 1 >= argc)
        {
            error = std::string("missing value for ") + argv[index];
            return false;
        }

        ++index;
        outValue = argv[index];
        return true;
    }

    // 資産の論理パスは ASCII だけを使う規則なので、0x80 以上のバイト(UTF-8 の多バイト文字の一部)を含むかを調べる。
    bool ContainsNonAsciiByte(std::string_view text)
    {
        for (const char character : text)
        {
            if (static_cast<unsigned char>(character) >= 0x80)
            {
                return true;
            }
        }
        return false;
    }

    bool ResolveTextureUsageOptions(CookOptions &options, NorvesLib::Tools::AssetCook::ErrorString &error)
    {
        if (options.Kind == "environment")
        {
            // 環境マップの圧縮品質と用途の指定は単体出力の共通処理で検査する。
            return true;
        }
        const bool bHasOrmSource = options.FirstOrmPath() != nullptr;
        if (options.Usage.empty())
        {
            if (bHasOrmSource || !options.Quality.empty() || options.bHasHeightRange || options.bRequire16Bit)
            {
                error = "--orm-*・--quality・--height-range・--require-16bit は --usage と一緒に指定してください";
                return false;
            }
            return true;
        }

        NorvesLib::Tools::AssetCook::TextureUsage usage{};
        if (!NorvesLib::Tools::AssetCook::ParseTextureUsage(options.Usage, usage))
        {
            error = "--usage は albedo・normal・orm・single・height16・hdr・rg16 のどれかです";
            return false;
        }

        if (options.Kind != "texture")
        {
            error = "--usage は --kind texture と一緒に指定してください";
            return false;
        }

        using NorvesLib::Tools::AssetCook::TextureFormatOverride;
        TextureFormatOverride formatOverride = TextureFormatOverride::Default;
        if (!options.Format.empty() &&
            !NorvesLib::Tools::AssetCook::ParseTextureFormatOverride(
                {options.Format.data(), options.Format.size()}, formatOverride))
        {
            error = "--usage と一緒の --format は hdr の rgba16f か、albedo・orm の bc3 だけです";
            return false;
        }
        const char* manifestFormat =
            NorvesLib::Tools::AssetCook::GetTextureUsageManifestFormat(usage, formatOverride);
        if (manifestFormat[0] == '\0')
        {
            error = "--usage と一緒の --format は hdr の rgba16f か、albedo・orm の bc3 だけです";
            return false;
        }
        options.Format = manifestFormat;

        if (!options.Quality.empty() && options.Quality != "fast" && options.Quality != "normal" && options.Quality != "best")
        {
            error = "--quality は fast・normal・best のどれかです";
            return false;
        }

        if (options.bHasHeightRange &&
            (usage != NorvesLib::Tools::AssetCook::TextureUsage::Height16 ||
             !std::isfinite(options.HeightRangeMin) || !std::isfinite(options.HeightRangeMax) ||
             options.HeightRangeMin >= options.HeightRangeMax))
        {
            error = "--height-range は --usage height16 で有限の min < max を指定してください";
            return false;
        }
        if (options.bRequire16Bit && usage != NorvesLib::Tools::AssetCook::TextureUsage::Height16 &&
            usage != NorvesLib::Tools::AssetCook::TextureUsage::Rg16)
        {
            error = "--require-16bit は --usage height16 か --usage rg16 と一緒に指定してください";
            return false;
        }

        if (usage == NorvesLib::Tools::AssetCook::TextureUsage::Orm)
        {
            // 詰め済みの ORM（glTF の ARM など。R=AO・G=粗さ・B=メタリックの1枚）は --input で、
            // 別々の元画像は --orm-* で渡す。両方は指定できない。
            if (!options.InputPath.empty() && bHasOrmSource)
            {
                error = "--usage orm は --input（詰め済みの1枚）か "
                        "--orm-ao・--orm-roughness・--orm-metallic・--orm-occlusion "
                        "のどちらか一方で指定してください";
                return false;
            }
            if (options.InputPath.empty() && !bHasOrmSource)
            {
                error = "--usage orm には --input か "
                        "--orm-ao・--orm-roughness・--orm-metallic・--orm-occlusion のどれか 1 "
                        "つが要ります";
                return false;
            }
        }
        else if (bHasOrmSource)
        {
            error = "--orm-* は --usage orm と一緒に指定してください";
            return false;
        }

        return true;
    }

    bool ParseCommandLine(int argc, char **argv, CookOptions &outOptions,
                          NorvesLib::Tools::AssetCook::ProvenanceCliOptions& provenance, std::string &error)
    {
        if (argc == 2 && std::string_view(argv[1]) == "--help")
        {
            error.clear();
            return false;
        }

        bool bAudioOffsetGiven = false;
        bool bInputGiven = false;
        bool bEmptyLiquidOption = false;
        for (int index = 1; index < argc; ++index)
        {
            const char* importError = nullptr;
            const auto provenanceArgument = NorvesLib::Tools::AssetCook::ParseProvenanceArgument(
                argc, argv, index, provenance, importError);
            if (provenanceArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Rejected)
            {
                error = importError;
                return false;
            }
            if (provenanceArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Accepted)
            {
                continue;
            }
            const auto importArgument = NorvesLib::Tools::AssetCook::ParseImportArgument(
                argc, argv, index, outOptions.ImportSettings, importError);
            if (importArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Rejected)
            {
                error = importError;
                return false;
            }
            if (importArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Accepted)
            {
                continue;
            }
            const auto skipArgument = NorvesLib::Tools::AssetCook::ParseSkipArgument(
                argv[index], outOptions.bSkipIfUnchanged, importError);
            if (skipArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Rejected)
            {
                error = importError;
                return false;
            }
            if (skipArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Accepted)
            {
                continue;
            }
            const auto skeletalArgument = NorvesLib::Tools::AssetCook::ParseSkeletalArgument(
                argc, argv, index, outOptions.SkeletalImport, importError);
            if (skeletalArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Rejected)
            {
                error = importError;
                return false;
            }
            if (skeletalArgument == NorvesLib::Tools::AssetCook::ImportArgumentResult::Accepted) continue;
            std::string argument = argv[index];
            std::string value;
            const size_t equals = argument.find('=');
            if (equals != std::string::npos)
            {
                value = argument.substr(equals + 1);
                argument = argument.substr(0, equals);
            }

            auto readValue = [&]() -> bool
            {
                if (equals == argument.npos && !ReadNextValue(argc, argv, index, value, error))
                {
                    return false;
                }
                if (value.empty() && (argument == "--out" || argument == "--manifest" || argument == "--logical" ||
                                      argument == "--entry" || argument == "--kind" || argument == "--entry-type"))
                {
                    bEmptyLiquidOption = true;
                }
                return true;
            };

            const bool bClipFlag = argument == "--clip-optimize" || argument == "--clip-quantize";
            bool clipConsumed = false;
            const char* clipValue = equals != std::string::npos ? value.c_str() :
                (bClipFlag || index + 1 >= argc ? nullptr : argv[index + 1]);
            if (!NorvesLib::Tools::AssetCook::TryParseClipOptimizeArgument(
                    argument, clipValue, outOptions.ClipOptimize, clipConsumed, error))
            {
                return false;
            }
            if (clipConsumed)
            {
                if (!bClipFlag && equals == std::string::npos)
                {
                    ++index;
                }
                continue;
            }

            if (argument == "--input")
            {
                if (!readValue())
                {
                    return false;
                }
                bInputGiven = true;
                outOptions.InputPath = value;
            }
            else if (argument == "--out")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.PackagePath = value;
            }
            else if (argument == "--manifest")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.ManifestPath = value;
            }
            else if (argument == "--reference-manifest")
            {
                if (!readValue() || value.empty())
                {
                    error = reinterpret_cast<const char*>(u8"--reference-manifest にファイルのパスを指定してください");
                    return false;
                }
                outOptions.ReferenceManifestPaths.emplace_back(value);
            }
            else if (argument == "--logical")
            {
                if (!readValue())
                {
                    return false;
                }
                if (ContainsNonAsciiByte(value))
                {
                    error = std::string(reinterpret_cast<const char*>(
                                u8"--logical は ASCII だけを使えます(資産の論理パスは ASCII の規則): ")) +
                            value;
                    return false;
                }
                outOptions.LogicalPath = value;
            }
            else if (argument == "--audio-logical")
            {
                if (!readValue() || value.empty() || ContainsNonAsciiByte(value))
                {
                    error = "--audio-logical には ASCII 文字だけで音声の論理パスを指定してください。";
                    return false;
                }
                outOptions.Video.AudioLogicalPath = value.c_str();
            }
            else if (argument == "--audio-offset-us")
            {
                if (!readValue())
                {
                    error = "--audio-offset-us に音声のずれを指定してください。";
                    return false;
                }
                const char* end = value.data() + value.size();
                const auto result = std::from_chars(value.data(), end, outOptions.Video.AudioOffsetMicroseconds);
                if (result.ec != std::errc{} || result.ptr != end)
                {
                    error = "--audio-offset-us には符号付き整数を指定してください。";
                    return false;
                }
                bAudioOffsetGiven = true;
            }
            else if (argument == "--kind")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.Kind = value;
            }
            else if (argument == "--entry")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.EntryName = value;
            }
            else if (argument == "--entry-type")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.EntryTypeText = value;
            }
            else if (argument == "--format")
            {
                if (!readValue())
                {
                    return false;
                }
                if (value.empty())
                {
                    error = "--format の値が空です";
                    return false;
                }
                outOptions.Format = value;
            }
            else if (argument == "--variant")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.Variant = value;
            }
            else if (argument == "--usage")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.Usage = NorvesLib::Core::Container::AnsiString(value.c_str());
            }
            else if (argument == "--luminance-scale-nits")
            {
                if (!readValue())
                {
                    error = "--luminance-scale-nits に輝度倍率を指定してください。";
                    return false;
                }
                const char* end = value.data() + value.size();
                const auto parsed = std::from_chars(value.data(), end, outOptions.LuminanceScaleNits);
                if (parsed.ec != std::errc{} || parsed.ptr != end ||
                    !std::isfinite(outOptions.LuminanceScaleNits) || outOptions.LuminanceScaleNits < 0.0f)
                {
                    error = "--luminance-scale-nits には float で表せる 0 以上の有限な数を指定してください。";
                    return false;
                }
                outOptions.bHasLuminanceScaleNits = true;
            }
            else if (argument == "--quality")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.Quality = NorvesLib::Core::Container::AnsiString(value.c_str());
            }
            else if (argument == "--orm-ao")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.OrmAoPath = value;
            }
            else if (argument == "--orm-roughness")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.OrmRoughnessPath = value;
            }
            else if (argument == "--fallback-min-triangles")
            {
                if (!readValue())
                {
                    return false;
                }
                char *end = nullptr;
                const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
                if (value.empty() || *end != '\0' || parsed > 1000000ul)
                {
                    error = "--fallback-min-triangles は 0〜1000000 "
                            "の整数で指定してください";
                    return false;
                }
                outOptions.FallbackMinTriangles = static_cast<uint32_t>(parsed);
            }
            else if (argument == "--dag-root-max-clusters")
            {
                if (!readValue())
                {
                    return false;
                }
                char *end = nullptr;
                const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
                if (value.empty() || *end != '\0' || parsed > 1000ul)
                {
                    error = "--dag-root-max-clusters は 0 から 1000 まで "
                            "の整数で指定してください";
                    return false;
                }
                outOptions.DagRootMaxClusters = static_cast<uint32_t>(parsed);
            }
            else if (argument == "--threads")
            {
                if (!readValue() || !ParseFluidLiquidThreads(value, outOptions.FluidLiquidThreads))
                {
                    error = "--threads には 1〜64 の整数を指定してください。";
                    return false;
                }
            }
            else if (argument == "--generate")
            {
                if (!readValue())
                {
                    return false;
                }
                // 区画の番号の形と範囲は SingleAssetCook の検査が確かめる
                if (value != "displaced-sphere" && value.rfind("terrain-tile:", 0) != 0 && !IsFluidLiquidGenerate(value))
                {
                    error = "--generate は fluid-flipbook:<記述のパス>・displaced-sphere・terrain-tile:<x>,<z>・terrain-tile:dem:<x>,<z>・"
                            "terrain-tile:dem-plain:<x>,<z>・terrain-tile:nvtrn:<x>,<z>・terrain-tile:nvtrn:outer:<x>,<z>・"
                            "terrain-tile:nvtrn:hole-lid:<id>（id は 1～4294967295 の整数）・"
                            "fluid-liquid:<記述のパス> を指定できます";
                    return false;
                }
                outOptions.Generate = NorvesLib::Core::Container::AnsiString(value.c_str());
            }
            else if (argument == "--flip-normal-y")
            {
                outOptions.bFlipNormalY = true;
            }
            else if (argument == "--height-range")
            {
                if (!readValue())
                {
                    return false;
                }
                const size_t comma = value.find(',');
                float minimum = 0.0f;
                float maximum = 0.0f;
                if (comma == std::string::npos)
                {
                    error = "--height-range は有限の 2 数を min,max（min < max）で指定してください";
                    return false;
                }
                const char* begin = value.data();
                const char* end = begin + value.size();
                const auto minResult = std::from_chars(begin, begin + comma, minimum);
                const auto maxResult = std::from_chars(begin + comma + 1, end, maximum);
                if (minResult.ec != std::errc{} || minResult.ptr != begin + comma ||
                    maxResult.ec != std::errc{} || maxResult.ptr != end ||
                    !std::isfinite(minimum) || !std::isfinite(maximum) || minimum >= maximum)
                {
                    error = "--height-range は有限の 2 数を min,max（min < max）で指定してください";
                    return false;
                }
                outOptions.bHasHeightRange = true;
                outOptions.HeightRangeMin = minimum;
                outOptions.HeightRangeMax = maximum;
            }
            else if (argument == "--strict")
            {
                if (equals != std::string::npos || outOptions.bStrictScatterEdits)
                {
                    error = equals != std::string::npos ? "--strict に値は指定できません" : "--strict が重複しています";
                    return false;
                }
                outOptions.bStrictScatterEdits = true;
            }
            else if (argument == "--require-16bit")
            {
                outOptions.bRequire16Bit = true;
            }
            else if (argument == "--orm-metallic")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.OrmMetallicPath = value;
            }
            else if (argument == "--orm-occlusion")
            {
                if (!readValue())
                {
                    return false;
                }
                outOptions.OrmOcclusionPath = value;
            }
            else
            {
                error = "unknown argument: " + argument;
                return false;
            }
        }

        if (IsFluidLiquidGenerate(outOptions.Generate))
        {
            if (bInputGiven)
            {
                error = "--generate fluid-liquid: と --input は併用できません。";
                return false;
            }
            if (bEmptyLiquidOption)
            {
                error = "液体の生成では出力先や資産の名前・種類に空の値を指定できません。";
                return false;
            }
            if (const char* reason = ApplyFluidLiquidDefaults(outOptions))
            {
                error = reason;
                return false;
            }
        }

        // ずれが 0 の明示指定は、設定値だけでは省略と区別できない。
        if (bAudioOffsetGiven && outOptions.Kind != "video")
        {
            error = "--audio-offset-us は --kind video のときだけ指定できます。";
            return false;
        }

        if (outOptions.ClipOptimize.bQuantize)
        {
            error = reinterpret_cast<const char*>(u8"この cook では --clip-quantize を指定できません");
            return false;
        }

        NorvesLib::Tools::AssetCook::ErrorString usageError;
        if (!ResolveTextureUsageOptions(outOptions, usageError))
        {
            error = ToStdString(usageError);
            return false;
        }
        return ValidateCookOptions(outOptions, error);
    }

    // --sample-terrain-grid <x>,<z> ...: 荒野の DEM の格子（WastelandTerrain::kDemGridDescriptorPath）を、クッカーと Game が
    // 使うのと同じ高さ場（TerrainHeightField::LoadGrid）として読み、渡した点の高さと法線を出す。
    // Scripts/Terrain/CheckHeightField.py がファイルの値と突き合わせる。標本の規則を確かめるため、前哨地の造成
    // （WastelandTerrain::LoadDemGrid が掛ける）は掛けずに読む
    bool RunTerrainGridSampleCommand(int argc, char **argv, int &outExitCode)
    {
        namespace Terrain = NorvesLib::Core::Rendering::Terrain;
        if (argc < 2 || std::string_view(argv[1]) != "--sample-terrain-grid")
        {
            return false;
        }
        outExitCode = 1;
        if (argc < 3)
        {
            std::cerr << "AssetCook error: --sample-terrain-grid には <x>,<z> を 1 つ以上渡してください\n";
            return true;
        }

        NorvesLib::Core::Container::AnsiString loadError;
        const auto field = Terrain::TerrainHeightField::LoadGrid(Terrain::WastelandTerrain::kDemGridDescriptorPath, loadError);
        if (!field)
        {
            std::cerr << "AssetCook error: " << loadError.c_str() << "\n";
            return true;
        }

        std::cout << std::setprecision(9) << "descriptor=" << Terrain::WastelandTerrain::kDemGridDescriptorPath
                  << "\npoint_count=" << (argc - 2) << "\n";
        for (int index = 2; index < argc; ++index)
        {
            const char *text = argv[index];
            char *end = nullptr;
            const float x = std::strtof(text, &end);
            if (end == text || *end != ',')
            {
                std::cerr << "AssetCook error: 点は <x>,<z> の形で渡してください: " << text << "\n";
                return true;
            }
            const char *zText = end + 1;
            const float z = std::strtof(zText, &end);
            if (end == zText || *end != '\0')
            {
                std::cerr << "AssetCook error: 点は <x>,<z> の形で渡してください: " << text << "\n";
                return true;
            }

            const int point = index - 2;
            const float height = field->SampleHeight(x, z);
            const Terrain::TerrainNormal normal = field->SampleNormal(x, z, 0.5f);
            std::cout << "point[" << point << "].x=" << x << "\npoint[" << point << "].z=" << z << "\npoint[" << point
                      << "].contains=" << (field->Contains(x, z) ? "true" : "false") << "\npoint[" << point << "].height=";
            if (std::isnan(height))
            {
                std::cout << "out_of_range\n";
            }
            else
            {
                std::cout << height << "\n";
            }
            std::cout << "point[" << point << "].normal=" << normal.X << "," << normal.Y << "," << normal.Z << "\n";
        }
        outExitCode = 0;
        return true;
    }

    // --sample-terrain-cliff-surface <points-file>: 荒野の近景の高さ場（前哨地の造成を掛けた、クックと同じ高さ場）を、
    // 崖の細部の焼きが頂点に使うのと同じ式で標本する。点の一覧は 1 行に「x z」。Battleship Rock の刻みが届く範囲と、
    // 点ごとの刻みの割合・押し出す前の面の高さ・押し出した後の位置を出す。Scripts/Terrain/CheckCarveContinuity.py が読む
    bool RunTerrainCliffSurfaceSampleCommand(int argc, char **argv, int &outExitCode)
    {
        namespace Terrain = NorvesLib::Core::Rendering::Terrain;
        if (argc < 2 || std::string_view(argv[1]) != "--sample-terrain-cliff-surface")
        {
            return false;
        }
        outExitCode = 1;
        if (argc != 3)
        {
            std::cerr << "AssetCook error: --sample-terrain-cliff-surface には点の一覧のファイルを 1 つ渡してください\n";
            return true;
        }
        std::ifstream points(argv[2]);
        if (!points)
        {
            std::cerr << "AssetCook error: 点の一覧のファイルを開けません: " << argv[2] << "\n";
            return true;
        }

        NorvesLib::Core::Container::AnsiString loadError;
        const auto field = Terrain::WastelandTerrain::LoadDemGrid(loadError);
        if (!field)
        {
            std::cerr << "AssetCook error: " << loadError.c_str() << "\n";
            return true;
        }

        double minX = 0.0;
        double maxX = 0.0;
        double minZ = 0.0;
        double maxZ = 0.0;
        NorvesLib::Tools::AssetCook::TerrainCliffCarveExtent(minX, maxX, minZ, maxZ);
        std::cout << std::setprecision(10) << "carve_extent=" << minX << "," << maxX << "," << minZ << "," << maxZ << "\n";
        double x = 0.0;
        double z = 0.0;
        size_t count = 0;
        while (points >> x >> z)
        {
            NorvesLib::Tools::AssetCook::TerrainCliffSurfaceSample sample;
            std::cout << "point=" << x << "," << z << ",";
            if (!NorvesLib::Tools::AssetCook::SampleTerrainCliffSurface(*field, x, z, sample))
            {
                std::cout << "out_of_range\n";
            }
            else
            {
                std::cout << sample.CarveAmount << "," << sample.BaseHeight << "," << sample.Position[0] << ","
                          << sample.Position[1] << "," << sample.Position[2] << "," << (sample.bDisplaced ? 1 : 0)
                          << "\n";
            }
            ++count;
        }
        if (!points.eof())
        {
            std::cerr << "AssetCook error: 点の一覧のファイルの " << (count + 1) << " 行目を読めません\n";
            return true;
        }
        std::cout << "point_count=" << count << "\n";
        outExitCode = 0;
        return true;
    }

    // --check-terrain-dem-seam <ax>,<az> <bx>,<bz>: DEM の隣り合う 2 区画（B は A の東か南の隣）を、クックと同じ引数で
    // LOD の階層まで焼いて、境の頂点が両区画で同じで、どの段でも境が固定されているかを確かめる。合格なら 0
    bool RunTerrainDemSeamCommand(int argc, char **argv, int &outExitCode)
    {
        if (argc < 2 || std::string_view(argv[1]) != "--check-terrain-dem-seam")
        {
            return false;
        }
        outExitCode = 1;
        uint32_t tiles[4] = {};
        bool bParsed = argc == 4;
        for (int index = 0; bParsed && index < 2; ++index)
        {
            const std::string_view text(argv[2 + index]);
            const size_t comma = text.find(',');
            bParsed = comma != std::string_view::npos;
            if (bParsed)
            {
                const auto x = std::from_chars(text.data(), text.data() + comma, tiles[index * 2]);
                const auto z = std::from_chars(text.data() + comma + 1, text.data() + text.size(), tiles[index * 2 + 1]);
                bParsed = x.ec == std::errc{} && x.ptr == text.data() + comma && z.ec == std::errc{} &&
                          z.ptr == text.data() + text.size();
            }
        }
        if (!bParsed)
        {
            std::cerr << "AssetCook error: --check-terrain-dem-seam には区画の番号 <ax>,<az> <bx>,<bz> を渡してください\n";
            return true;
        }

        bool bPass = false;
        NorvesLib::Core::Container::AnsiString report;
        NorvesLib::Core::Container::AnsiString error;
        if (!NorvesLib::Tools::AssetCook::CheckTerrainDemTileSeam(tiles[0], tiles[1], tiles[2], tiles[3], bPass, report,
                                                                  error))
        {
            std::cerr << "AssetCook error: " << error.c_str() << "\n";
            return true;
        }
        std::cout << report.c_str();
        outExitCode = bPass ? 0 : 1;
        return true;
    }

    void PrintUsage()
    {
        std::cerr
            << "Usage: AssetCook --inspect <model.gltf|model.glb>\n"
            << "       AssetCook --verify-pack <dir>  (配布フォルダのパックとマニフェストを検査)\n"
            << "       AssetCook --pack-spec <spec.json> --runtime-root <dir> [--source-root <dir>] [--manifest <file>]\n"
            << "         version は 1。packs に name と unit（world_cell、terrain_tile、character、shared）を指定します。\n"
            << "         assets に pack、kind（raw、texture、model、audio）、source_path、logical_path、format、entry_name を指定します。\n"
            << "         variant を省略すると default_variant（既定は default）を使います。entry_type は省略できます。\n"
            << "         各行の compression に none か zstd を指定すると、その行の本体だけに適用します。\n"
            << "         省略時は Tex0、Aud0、Aud1、Vid0 が none、ほかの種別は zstd です。\n"
            << "         model の generated_compression には生成する画像や衝突形状のエントリ名をキーに、none か zstd を指定します。\n"
            << "         例  \"generated_compression\": {\"items/m.img0.nvtex\": \"zstd\", \"items/m.collision\": \"none\"}。省略した名前には種別ごとの既定を使います。\n"
            << "         texture は usage があれば format を省略できます。別々の元画像には source_path の代わりに orm_sources を使います。\n"
            << "         texture の任意項目は quality、flip_normal_y、height_range、require_16bit です。\n"
            << "         model には generate、fallback_min_triangles、dag_root_max_clusters、model_textures、model_external_images も指定できます。\n"
            << "         model と audio には import_settings と sidecar（required、none）も指定できます。\n"
            << "         マニフェストは今回の spec の参照だけで作り直します。既存の参照は引き継ぎません。\n"
            << "       AssetCook --asset-set <spec.json> --runtime-root <new-or-managed-directory> [--source-root <directory>] [--manifest <file>] [--require-provenance] [--strict-provenance]\n"
            << "       AssetCook --recover --runtime-root <directory>  (recover fixed pending in parent workspace, including siblings)\n"
            << "       AssetCook --generate fluid-flipbook:<記述のパス> [--out <フォルダ>] [--threads <1～64>]\n"
            << "       AssetCook --bake-dfg-lut --out <DfgLutGgxSmith256.bin>\n"
            << "       AssetCook --sample-terrain-grid <x>,<z> [<x>,<z> ...]\n"
            << "       AssetCook --check-terrain-dem-seam <ax>,<az> <bx>,<bz>\n"
            << "       AssetCook --check-grass-field --package <pkg> --entry <名前> --source <配置.json>  (草の場を元の入力と照合)\n"
            << "       AssetCook --input <配置.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind world --entry <entry.nvgfld> --entry-type Gfd0 --format nvgfld.v0  (草の場を焼く)\n"
            << "       AssetCook --generate fluid-liquid:<記述のパス> [--out <package>] [--manifest <manifest.json>] "
            << "[--logical <path>] [--entry <名前>] [--variant <名前>] [--threads <1〜64>]\n"
            << "         --kind world --format nvvat.v0 --entry-type Vat0 は固定です。取り込み設定は指定できません。\n"
            << "       AssetCook --input <列.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind world --entry <entry.nvvat> --entry-type Vat0 --format nvvat.v0 [--variant <名前>]\n"
            << "       AssetCook --input <nav.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind world --entry <entry.nvnav> --entry-type Nav0 --format nvnav.v0 [--variant <name>]\n"
            << "       AssetCook --input <file> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind raw --entry <entry> --entry-type Raw "
            << "--format raw.v0 --variant default\n"
            << "       AssetCook --input <環境.hdr|環境.exr> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind environment --entry <名前> --entry-type Tex0 --format nvenv.v0.equirect "
            << "[--luminance-scale-nits <値>] [--quality fast|normal|best] [--variant <名前>]\n"
            << "       AssetCook --input <image> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind texture --entry <entry.nvtex> --entry-type Tex0 "
            << "--format nvtex.v0.rgba8.srgb|nvtex.v0.rgba8.linear|nvtex.v0.rg8.linear|nvtex.v0.r8.linear|nvtex.v0.2.bc7.srgb|nvtex.v0.2.bc5.linear|nvtex.v0.2.bc7.linear|nvtex.v0.2.bc4.linear|nvtex.v0.2.r16.linear "
            << "--variant default\n"
            << "       AssetCook --input <model.gltf> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind model --entry <entry.nvmesh> --entry-type Msh0 "
            << "--format nvmesh.v0.mesh3d.pnt.u32.clustered "
            << "--variant default\n"
            << "       AssetCook --input <model.gltf> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind model --entry <entry.nvskel> --entry-type Skl0 "
            << "--format nvskel.v0.skinned.pnujiw.u32 "
            << "--variant default\n"
            << "       AssetCook --input <file.furmat.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind material --entry <entry.nvmat> --entry-type Mat0 "
            << "--format nvmat.v0.fur --variant default [--reference-manifest <path>]...\n"
            << "       AssetCook --input <audio.wav> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind audio --entry <entry.nvaud> --entry-type Aud0 "
            << "--format nvaud.v0.pcm16 --variant default\n"
            << "       AssetCook --input <audio.wav> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind audio --entry <entry.nvaud> --entry-type Aud1 "
            << "--format nvaud.v1.pcm16 --variant default\n"
            << "       AssetCook --input <audio.ogg> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind audio --entry <entry.nvaud> --entry-type Aud1 "
            << "--format nvaud.v1.vorbis --variant default\n"
            << "       AssetCook --input <video.ivf> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind video --entry <entry.nvvid> --entry-type Vid0 "
            << "--format nvvid.v0.av1.yuv420p10 --variant default [--audio-logical <path> [--audio-offset-us <integer>]]\n"
            << "         IVF のヘッダと同じ寸法の AV1（10bit・4:2:0）を全コマ復号し、Y・U・V 各面のハッシュをマニフェストの動画の行にある metadata.frame_hashes に記録します。\n"
            << "         --audio-logical には映像と一緒に再生する音声の論理パスを ASCII で指定します。\n"
            << "         --audio-offset-us は映像に対する音声のずれをマイクロ秒で指定します。"
            << "正なら音声の開始を遅らせ、負なら音声の先頭をその分だけ飛ばします。\n"
            << "       AssetCook --input <terrain_spec.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind world --entry <entry.nvtrn> --entry-type Trn0 "
            << "--format nvtrn.v0.height16\n"
            << "       AssetCook --input <spec.scatter.json|list.placement.json> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind world --entry <entry.nvsct> --entry-type Sct0 "
            << "--format nvsct.v0.inst16 [--strict]\n"
            << "         --strict を付けると、散布の修正対象が見つからない場合は出力を書き込まずに終了します。\n"
            << "       AssetCook --input <terrain_spec.json|terrain.nvtrn> --out <package> --manifest <manifest.json> "
            << "--logical <path> --kind model --entry <entry.nvmesh> --entry-type Msh0 "
            << "--format nvmesh.v1.mesh3d.pnt.u32.lodgraph --variant default --generate terrain-tile:nvtrn:<x>,<z>\n"
            << "       外周区画: 同じ指定で --generate terrain-tile:nvtrn:outer:<x>,<z>\n"
            << "       地表の穴の蓋: --generate terrain-tile:nvtrn:hole-lid:<id>（1～4294967295）。"
            << "--logical に穴の表の蓋の論理パスを指定します。\n"
            << "テクスチャ用途: --usage albedo|normal|orm|single|height16|hdr|rg16\n"
            << "用途の形式: [--format rgba16f（hdr）|bc3（albedo・orm）]（hdr の既定は BC6H）\n"
            << "用途の設定: [--quality fast|normal|best] [--flip-normal-y（normal のみ）]\n"
            << "高さの範囲: [--height-range <min>,<max>]（height16 のみ。有限の min < max）\n"
            << "入力の精度: [--require-16bit]（height16・rg16 の 8bit 入力を拒否）\n"
            << "単体の cook の生成元の記録: [--provenance <file>] [--require-provenance] [--strict-provenance]\n"
            << "model・audio・world（nvvat.v0 のみ）の取り込み設定: [--import-settings <file>] [--require-sidecar] または [--no-sidecar]\n"
            << "model のみ: [--skip-if-unchanged]\n"
            << "  --model-textures=rgba8  モデルの材質画像を無圧縮の RGBA8 で出力\n"
            << "  --model-external-images=reference  外部画像を焼かずに元の論理パスを材質に残す（nvmesh v0 と lodgraph）\n"
            << "Skeletal import: [--skin-influences strict|reduce] [--skin-warn-dropped-weight 0..1] [--skin-fail-dropped-weight 0..1]\n"
            << "Cubic bake: [--cubicspline reject|bake] [--cubic-translation-tolerance meters] [--cubic-rotation-tolerance-deg degrees] [--cubic-scale-tolerance value]\n"
            << "Bake budgets: [--cubic-max-depth 0..24] [--cubic-max-channel-samples 2..1048576] [--cubic-max-asset-samples 2..4194304]\n"
            << "Morph import: [--morph reject|drop]\n"
            << reinterpret_cast<const char*>(u8"クリップ設定: [--clip-optimize] [--clip-quantize] [--clip-max-vertex-error-m <m>] [--clip-max-joint-error-m <m>] ")
            << "[--clip-max-rotation-error-deg <deg>] [--clip-report <path>]\n";
    }

    bool InspectModelFile(const std::filesystem::path& input, auto& error)
    {
        std::filesystem::path path;
        if (!MakeAbsolutePath(input,path,error))
        {
            return false;
        }
        NorvesLib::Core::Container::VariableArray<uint8_t> bytes;
        if (!ReadSkeletalBinaryFile(path,bytes,error))
        {
            return false;
        }
        NorvesLib::Tools::AssetCook::ModelInspection result;
        NorvesLib::Core::Container::AnsiString inspectError;
        if (!NorvesLib::Tools::AssetCook::InspectGltfModelNativePath(bytes.data(),bytes.size(),path,result,inspectError))
        {
            error.assign(inspectError.data(),inspectError.size());
            return false;
        }
        const auto& geometry=result.Geometry;
        const char* axes[]={"X","Y","Z"};
        std::cout << std::setprecision(17)
            << "inspection_version=1\nposition_space=mesh_local_before_import\nimport_settings_applied=false\n"
            << "weld_mode=exact_numeric_position\ncomponent_mode=shared_vertex_including_unreferenced\n"
            << "image_sample_domain=decoded_integer_unlinearized\nmaterial_scope=core_and_optional_emissive_strength\n"
            << "vertex_count=" << geometry.VertexCount << "\ntriangle_count=" << geometry.TriangleCount
            << "\nwelded_vertex_count=" << geometry.WeldedVertexCount
            << "\ncomponent_count=" << geometry.ConnectedComponentCount
            << "\nzero_normal_count=" << geometry.ZeroNormalCount << "\n";
        for (size_t axis=0;axis<3;++axis)
        {
            std::cout << "bounds." << axes[axis] << ".min=" << geometry.Minimum[axis]
                << "\nbounds." << axes[axis] << ".max=" << geometry.Maximum[axis]
                << "\nlength." << axes[axis] << "=" << geometry.Length[axis] << "\n";
        }
        std::cout << "longest_axis=" << axes[geometry.LongestAxis] << "\nimage_count=" << result.Images.size() << "\n";
        for (size_t index=0;index<result.Images.size();++index)
        {
            const auto& image=result.Images[index];
            std::cout << "image[" << index << "].width=" << image.Width << "\nimage[" << index << "].height=" << image.Height
                << "\nimage[" << index << "].channels=" << image.Channels << "\nimage[" << index << "].bits=" << image.BitsPerChannel << "\n";
            for (size_t channel=0;channel<image.Channels;++channel)
            {
                std::cout << "image[" << index << "].channel[" << channel << "].min=" << image.Channel[channel].Minimum
                    << "\nimage[" << index << "].channel[" << channel << "].max=" << image.Channel[channel].Maximum
                    << "\nimage[" << index << "].channel[" << channel << "].mean=" << image.Channel[channel].Mean << "\n";
            }
        }
        std::cout << "material_count=" << result.Materials.size() << "\n";
        if (result.bHasMaterial)
        {
            std::cout << "primitive_material=" << result.MaterialIndex << "\n";
        }
        else
        {
            std::cout << "primitive_material=default\ndefault_material.base_color=1,1,1,1\n"
                << "default_material.metallic=1\ndefault_material.roughness=1\ndefault_material.emissive=0,0,0\n"
                << "default_material.alpha_mode=OPAQUE\ndefault_material.double_sided=false\n";
        }
        for (size_t index=0;index<result.Materials.size();++index)
        {
            const auto& material=result.Materials[index];
            const char* alpha=material.AlphaMode==NorvesLib::Tools::AssetCook::InspectionAlphaMode::Opaque ? "OPAQUE" :
                material.AlphaMode==NorvesLib::Tools::AssetCook::InspectionAlphaMode::Mask ? "MASK" : "BLEND";
            std::cout << "material[" << index << "].base_color=" << material.BaseColor[0] << "," << material.BaseColor[1]
                << "," << material.BaseColor[2] << "," << material.BaseColor[3]
                << "\nmaterial[" << index << "].metallic=" << material.Metallic
                << "\nmaterial[" << index << "].roughness=" << material.Roughness
                << "\nmaterial[" << index << "].emissive=" << material.Emissive[0] << "," << material.Emissive[1] << "," << material.Emissive[2]
                << "\nmaterial[" << index << "].emissive_strength=" << material.EmissiveStrength
                << "\nmaterial[" << index << "].normal_scale=" << material.NormalScale
                << "\nmaterial[" << index << "].occlusion_strength=" << material.OcclusionStrength
                << "\nmaterial[" << index << "].alpha_mode=" << alpha
                << "\nmaterial[" << index << "].alpha_cutoff=" << material.AlphaCutoff
                << "\nmaterial[" << index << "].double_sided=" << (material.bDoubleSided ? "true" : "false") << "\n";
        }
        // boundsだけでは頭の向き/符号/実寸を決められない。恒等templateだけをstdoutへ出す。
        std::cout << "candidate_up_assumption=+Y\nforward_axis_candidates="
            << (geometry.Length[2]>=geometry.Length[0] ? "Z,X" : "X,Z")
            << "\nforward_sign=manual\nsettings_template_requires_manual_units_and_axes=true\n"
            << "settings_template={\"version\":1,\"units\":{\"scale\":1},\"axes\":{\"up\":\"+Y\",\"forward\":\"+Z\"},\"origin\":{\"mode\":\"keep\"}}\n";
        return true;
    }

}

int main(int argc, char **argv)
{
    int fluidExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunFluidFlipbookCommand(argc, argv, fluidExitCode))
    {
        return fluidExitCode;
    }
    int packExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunPackSpecCommand(argc, argv, packExitCode))
    {
        return packExitCode;
    }
    int verifyExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunPackVerifyCommand(argc, argv, verifyExitCode))
    {
        return verifyExitCode;
    }
    int navExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunNavCookCommand(argc, argv, navExitCode))
    {
        return navExitCode;
    }
    int grassExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunGrassFieldCheckCommand(argc, argv, grassExitCode))
    {
        return grassExitCode;
    }
    int vfxExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunVfxEffectCookCommand(argc, argv, vfxExitCode))
    {
        return vfxExitCode;
    }
    int shaderExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunShaderBakeCommand(argc, argv, shaderExitCode))
    {
        return shaderExitCode;
    }
    int dfgExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunDfgLutBakeCommand(argc, argv, dfgExitCode))
    {
        return dfgExitCode;
    }
    int rigExitCode = 0;
    if (NorvesLib::Tools::AssetCook::Detail::RunRigRetargetCommand(argc, argv, rigExitCode))
    {
        return rigExitCode;
    }
    if (NorvesLib::Tools::AssetCook::RunRigSplitFileCommand(argc, argv, rigExitCode))
    {
        return rigExitCode;
    }
    int roleExitCode = 0;
    if (NorvesLib::Tools::AssetCook::RunSkeletalRoleFileCommand(argc, argv, roleExitCode)) return roleExitCode;
    int assetSetExitCode=0;
    if (NorvesLib::Tools::AssetCook::RunTextureAssetSetCommand(argc,argv,assetSetExitCode)) return assetSetExitCode;
    int terrainExitCode = 0;
    if (RunTerrainGridSampleCommand(argc, argv, terrainExitCode)) return terrainExitCode;
    if (RunTerrainDemSeamCommand(argc, argv, terrainExitCode)) return terrainExitCode;
    if (RunTerrainCliffSurfaceSampleCommand(argc, argv, terrainExitCode)) return terrainExitCode;
    if (NorvesLib::Tools::AssetCook::RunCookedTerrainSampleCommand(argc, argv, terrainExitCode)) return terrainExitCode;
    if (NorvesLib::Tools::AssetCook::RunPlacementGroundWriteCommand(argc, argv, terrainExitCode))
    {
        return terrainExitCode;
    }
    std::filesystem::path inspectPath;
    const char* inspectError=nullptr;
    const auto inspect=NorvesLib::Tools::AssetCook::ParseInspectCommandLine(argc,argv,inspectPath,inspectError);
    if (inspect!=NorvesLib::Tools::AssetCook::ImportArgumentResult::Unhandled)
    {
        std::string error;
        if (inspect==NorvesLib::Tools::AssetCook::ImportArgumentResult::Rejected || !InspectModelFile(inspectPath,error))
        {
            std::cerr << "AssetCook error: " << (inspectError ? inspectError : error.c_str()) << "\n";
            return 1;
        }
        return 0;
    }
    CookOptions options;
    std::string error;
    NorvesLib::Tools::AssetCook::ProvenanceCliOptions provenance;
    if (!ParseCommandLine(argc, argv, options, provenance, error))
    {
        PrintUsage();
        if (!error.empty())
        {
            std::cerr << "AssetCook error: " << error << "\n";
        }
        return error.empty() ? 0 : 1;
    }

    NorvesLib::Core::Container::AnsiString cookError;
    auto request = NorvesLib::Tools::AssetCook::Detail::MakeSingleCookRequest(options);
    const bool bSucceeded = NorvesLib::Tools::AssetCook::PrepareSingleCookProvenance(
        options.PrimaryInputPath(), request.LogicalPath, provenance, request.Provenance, cookError) &&
        NorvesLib::Tools::AssetCook::CookSingleAsset(request, cookError);
    error = NorvesLib::Tools::AssetCook::Detail::ToStdString(cookError);
    if (!bSucceeded)
    {
        std::cerr << (request.bStrictScatterEdits ? "エラー: " : "AssetCook error: ") << error << "\n";
        return 1;
    }

    return 0;
}
