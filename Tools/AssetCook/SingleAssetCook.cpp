// 再利用可能な単体cook。入力bufferを出力完了まで同じ呼出し内で保持する。
#include "SingleAssetCook.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "AssetCookLegacyOptions.h"
#include "AssetCookOutput.h"
#include "CookOutputSetGuard.h"
#include "CookerRevisions.h"
#include "MeshMaterialV1Plan.h"
#include "Asset/CookedEnvironmentFormat.h"
#include "EnvironmentCooker.h"
#include "PackWriter.h"
#include "Rendering/LightingPass.h"
#include "Asset/CookedVideoFormat.h"
#include "Asset/CookedTerrainFormat.h"
#include "NativeCookPath.h"
#include "Resource/ImportSettingsFile.h"
#include "RigRetargetCook.h"
#include "RigSingleCook.h"
#include "SkeletalRoleFileCook.h"
#include "SkeletalRoleFileInput.h"
#include "TerrainSpec.h"
#include "FurMaterialCooker.h"
#include "GrassFieldCooker.h"
#include "FluidLiquidBaker.h"
#include "FluidLiquidCli.h"
#include "MeshSequenceCooker.h"
#include "Asset/CookedMeshSequenceFormat.h"
#include "ScatterSpec.h"
#include "Scatter/ScatterEdits.h"
#include "Asset/CookedGrassFieldFormat.h"
#include "Text/JsonWriter.h"
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <fstream>
#include <limits>
#include <utility>
#if defined(_WIN32)
#include <psapi.h>
#endif

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Detail::Utf8Text;

        BlockQuality ResolveBlockQuality(const Core::Container::AnsiString& quality)
        {
            if (quality == "fast")
            {
                return BlockQuality::Fast;
            }
            if (quality == "best")
            {
                return BlockQuality::Best;
            }
            return BlockQuality::Normal;
        }

        bool ResolveTextureUsageFormat(TextureUsage usage, Core::Container::AnsiStringView manifestFormat,
                                       TextureFormatOverride& outFormat) noexcept
        {
            constexpr TextureFormatOverride formats[] = {
                TextureFormatOverride::Default,
                TextureFormatOverride::Rgba16F,
                TextureFormatOverride::BC3,
            };
            for (const TextureFormatOverride format : formats)
            {
                const char* name = GetTextureUsageManifestFormat(usage, format);
                if (name[0] != '\0' && manifestFormat == Core::Container::AnsiStringView(name))
                {
                    outFormat = format;
                    return true;
                }
            }
            return false;
        }
    }

    namespace
    {
        bool EncodeClipReportText(const Core::Container::String& text, std::string& out)
        {
            using Char = Core::Container::String::value_type;
            const Core::Container::Span<const Char> units{text.data(), text.size()};
            const auto measured = Core::Asset::MeasureSkeletalNameEncoding(2, units);
            if (!measured.Succeeded()) return false;
            Core::Container::VariableArray<uint8_t> bytes(measured.ByteCount);
            if (!Core::Asset::EncodeSkeletalWireName(2, units, {bytes.data(), bytes.size()}).Succeeded()) return false;
            out.assign(bytes.begin(), bytes.end());
            return true;
        }

    }

    bool RunClipOptimizeStage(const ClipOptimizeCookOptions& options, const Core::Animation::ClipOptimizeRig& rig,
                              Core::Container::VariableArray<Core::Skeletal::SkeletalAnimationClip>& clips,
                              std::string& error)
    {
        Core::Animation::ClipCompressionReport report;
        Core::Container::VariableArray<Core::Skeletal::SkeletalAnimationClip> optimized;
        const bool succeeded = Core::Animation::OptimizeSkeletalClips(rig, clips, optimized, options.Settings, report);
        if (!succeeded && (!EncodeClipReportText(report.FailureReason, error) || error.empty()))
        {
            error = Utf8Text(u8"クリップの最適化に失敗しました");
            report.FailureReason = error.c_str();
        }
        if (!options.ReportPath.empty())
        {
            Core::Container::String json;
            std::string utf8;
            if (!Core::Animation::WriteClipCompressionReportJson(report, json) || !EncodeClipReportText(json, utf8))
            {
                error = Utf8Text(u8"クリップ最適化レポートを JSON に変換できません");
                return false;
            }
            std::ofstream stream(options.ReportPath, std::ios::binary | std::ios::trunc);
            if (stream)
            {
                stream.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
                stream.close();
            }
            if (!stream)
            {
                error = Utf8Text(u8"クリップ最適化レポートを書き込めません");
                return false;
            }
        }
        if (!succeeded) return false;
        clips = std::move(optimized);
        return true;
    }

    namespace
    {
        using namespace Detail;
        constexpr char ModelTexturesSkeletalError[] =
            "--model-textures=rgba8 は静的モデル（nvmesh）の cook だけで使えます";
        constexpr char ExternalImagesFormatError[] =
            "--model-external-images=reference は nvmesh v0 と lodgraph の静的モデルだけで使えます";
        constexpr char MeshV0Format[] = "nvmesh.v0.mesh3d.pnt.u32.clustered";
        constexpr char LodGraphFormat[] = "nvmesh.v1.mesh3d.pnt.u32.lodgraph";

        bool CanReferenceExternalModelImages(Core::Container::AnsiStringView format,
                                             const SkeletalRoleFileRequest& role)
        {
            return (format == Core::Container::AnsiStringView(MeshV0Format) ||
                    format == Core::Container::AnsiStringView(LodGraphFormat)) &&
                   !HasSkeletalRoleFileRequest(role);
        }

        bool HasUnsupportedModelTextureTarget(Core::Container::AnsiStringView format,
                                              const SkeletalRoleFileRequest& role)
        {
            return IsSupportedSkeletalCookFormat(format) || IsRigSingleFormat(format) ||
                   HasSkeletalRoleFileRequest(role);
        }

        bool VerifyInputBytes(const CookOptions& options, const std::filesystem::path& inputPath,
                              Core::Container::Span<const uint8_t> bytes, std::string& error)
        {
            Core::Container::AnsiString reason;
            if (!VerifyCookProvenanceSource(options.Provenance, inputPath, bytes, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }
            return true;
        }

        bool PrepareAssetReference(const CookOptions& options, Core::Asset::AssetCookedReference& reference,
                                   std::string& error)
        {
            std::string logicalPath;
            std::string entryName;
            if (!NormalizeManifestPathField("logical_path", options.LogicalPath, logicalPath, error) ||
                !NormalizeManifestPathField("entry_name", options.EntryName, entryName, error) ||
                !ValidateAsciiJsonField("variant", options.Variant, error) ||
                !ValidateAsciiJsonField("format", options.Format, error))
            {
                return false;
            }

            std::string entryTypeText;
            if (!ParseEntryType(options.EntryTypeText, reference.EntryType, entryTypeText, error))
            {
                return false;
            }
            reference.LogicalPath = logicalPath;
            reference.EntryName = entryName;
            reference.EntryTypeText = entryTypeText;
            reference.Variant = options.Variant;
            reference.Format = options.Format;
            reference.CookedVersion = 0;
            return true;
        }

        bool ReadRawOrTextureInput(const CookOptions& options, const std::filesystem::path& inputPath,
                                   std::vector<uint8_t>& inputBytes, Core::Asset::AssetCookedReference& reference,
                                   std::string& error)
        {
            // ORM の各画像は、用途に応じた変換の中で読み込む。
            if (!inputPath.empty() &&
                (!ReadBinaryFile(inputPath, inputBytes, error) ||
                 !VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error)))
            {
                return false;
            }

            return PrepareAssetReference(options, reference, error);
        }

        bool CookRawPayload(const CookOptions& options, const std::filesystem::path& inputPath,
                            CookedAssetPayload& payload, std::string& error,
                            std::vector<uint8_t>* packageInput = nullptr)
        {
            std::vector<uint8_t> inputBytes;
            auto& reference = payload.Reference;
            if (!ReadRawOrTextureInput(options, inputPath, inputBytes, reference, error))
            {
                return false;
            }
            reference.Kind = AssetKind::Raw;
            reference.SourceHash = ComputeAssetPackagePayloadHash(inputBytes.data(), inputBytes.size());
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);

            // 単体出力では読み込み用の配列をそのままパッケージ作成と検証に使う。
            if (packageInput)
            {
                *packageInput = std::move(inputBytes);
            }
            else
            {
                payload.Bytes.assign(inputBytes.begin(), inputBytes.end());
            }
            return true;
        }

        bool WriteRawOrTextureAsset(const CookOptions& options, const std::filesystem::path& packagePath,
                                    const std::filesystem::path& manifestPath,
                                    const Core::Asset::AssetCookedReference& reference,
                                    const std::vector<uint8_t>& bytes, std::string& error)
        {
            const std::filesystem::path manifestParent = manifestPath.parent_path();
            std::string cookedPackagePath;
            if (!MakeCookedPackageManifestPath(packagePath, manifestParent, cookedPackagePath, error))
            {
                return false;
            }

            const auto logicalPath = ToStdString(reference.LogicalPath);
            const auto entryName = ToStdString(reference.EntryName);
            uint64_t cookedHash = 0;
            std::vector<uint8_t> packageBytes;
            if (!BuildSingleEntryPackage(entryName, reference.EntryType, bytes, packageBytes, cookedHash, error))
            {
                return false;
            }

            std::string manifestJson;
            if (!BuildManifestJson(logicalPath,
                                   options.Kind,
                                   reference.SourceHash,
                                   options.Variant,
                                   options.Format,
                                   cookedPackagePath,
                                   entryName,
                                   ToStdString(reference.EntryTypeText),
                                   cookedHash,
                                   manifestJson,
                                   error,
                                   options.Provenance.bPresent ? &options.Provenance.Value : nullptr))
            {
                return false;
            }

            if (!WriteBinaryFile(packagePath, packageBytes, error) ||
                !WriteTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }

            const auto validatePackage = reference.Kind == AssetKind::Texture
                ? ValidateCookedTexturePackageOutput : ValidatePackageOutput;
            return validatePackage(packagePath, entryName, reference.EntryType, bytes, error) &&
                   ValidateManifestOutput(manifestPath, manifestJson, error) &&
                   ValidateAssetSystemOutput(manifestPath, manifestJson, logicalPath, reference.Kind, options.Variant,
                                             bytes, error);
        }

        bool CookRawAsset(const CookOptions& options, std::string& error)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }

            CookedAssetPayload payload;
            std::vector<uint8_t> inputBytes;
            if (!CookRawPayload(options, inputPath, payload, error, &inputBytes) ||
                !WriteRawOrTextureAsset(options, packagePath, manifestPath, payload.Reference, inputBytes, error))
            {
                return false;
            }

            std::cerr << "AssetCook wrote package=\"" << packagePath.generic_string()
                      << "\" manifest=\"" << manifestPath.generic_string()
                      << "\" bytes=" << inputBytes.size() << "\n";
            return true;
        }

        struct TexturePayloadInfo
        {
            TextureCookResult Result;
            size_t SourceBytes = 0;
            int64_t CookElapsedMs = 0;
        };

        bool CookTexturePayload(const CookOptions& options, const std::filesystem::path& inputPath,
                                CookedAssetPayload& payload, TexturePayloadInfo& info,
                                Core::Container::VariableArray<std::filesystem::path>& inputFiles,
                                std::string& error, std::vector<uint8_t>* packageInput = nullptr)
        {
            std::vector<uint8_t> inputBytes;
            auto& reference = payload.Reference;
            if (!ReadRawOrTextureInput(options, inputPath, inputBytes, reference, error))
            {
                return false;
            }

            if (reference.EntryTypeText != "Tex0")
            {
                error = "--kind texture には --entry-type Tex0 を指定してください。";
                return false;
            }

            NorvesLib::Core::Container::AnsiString sourceNameUtf8;
            if (!EncodeCookPathUtf8(inputPath, sourceNameUtf8))
            {
                error = "テクスチャの入力パスを UTF-8 に変換できません。";
                return false;
            }
            auto& textureResult = info.Result;
            // ORM の元画像は枠ごとに有無・大きさ・中身を並べてハッシュを求める。
            std::vector<uint8_t> sourceHashBytes;
            const auto cookStart = std::chrono::steady_clock::now();
            NorvesLib::Tools::AssetCook::ErrorString cookError;
            if (options.Usage.empty())
            {
                if (!NorvesLib::Tools::AssetCook::CookTextureToNvtex(
                        inputBytes.data(), inputBytes.size(), options.Format, sourceNameUtf8, textureResult, cookError))
                {
                    error = ToStdString(cookError);
                    return false;
                }
                sourceHashBytes = inputBytes;
            }
            else
            {
                using namespace NorvesLib::Tools::AssetCook;
                TextureUsageCookParams cookParams;
                if (!ParseTextureUsage(options.Usage, cookParams.Usage))
                {
                    error = "--usage は albedo・normal・orm・single・height16・hdr・rg16 "
                            "のどれかです";
                    return false;
                }
                if (!ResolveTextureUsageFormat(cookParams.Usage, {options.Format.data(), options.Format.size()},
                                               cookParams.FormatOverride))
                {
                    error = "テクスチャ用途と形式の指定が一致しません";
                    return false;
                }
                cookParams.Quality = ResolveBlockQuality(options.Quality);

                TextureSourceImage mainSource;
                OrmSourceImages ormSources;
                std::vector<uint8_t> ormBytes[4];
                ErrorString ormNames[4];
                cookParams.bFlipNormalY = options.bFlipNormalY;
                cookParams.bHasHeightRange = options.bHasHeightRange;
                cookParams.HeightRangeMin = options.HeightRangeMin;
                cookParams.HeightRangeMax = options.HeightRangeMax;
                cookParams.bRequire16Bit = options.bRequire16Bit;
                if (cookParams.Usage == TextureUsage::Orm && options.InputPath.empty())
                {
                    const auto ormPaths = options.OrmPaths();
                    const auto& primaryPath = options.PrimaryInputPath();
                    TextureSourceImage *ormSlots[4] = {&ormSources.Ao, &ormSources.Roughness, &ormSources.Metallic,
                                                       &ormSources.Occlusion};
                    for (int slot = 0; slot < 4; ++slot)
                    {
                        // 遮蔽の枠（4 枠目）は有るときだけ印に足す。無い ORM の印は 3 枠だけのときと同じバイト列にする
                        if (slot < 3 || !ormPaths[slot]->empty())
                        {
                            sourceHashBytes.push_back(ormPaths[slot]->empty() ? 0 : 1);
                        }
                        if (ormPaths[slot]->empty())
                        {
                            continue;
                        }

                        std::filesystem::path slotPath;
                        if (!MakeAbsolutePath(*ormPaths[slot], slotPath, error) ||
                            !ReadBinaryFile(slotPath, ormBytes[slot], error) ||
                            (ormPaths[slot] == &primaryPath &&
                             !VerifyInputBytes(options, slotPath, {ormBytes[slot].data(), ormBytes[slot].size()}, error)))
                        {
                            return false;
                        }
                        inputFiles.push_back(slotPath);

                        if (!EncodeCookPathUtf8(slotPath, ormNames[slot]))
                        {
                            error = "ORM の元画像のパスを UTF-8 に変換できません。";
                            return false;
                        }
                        ormSlots[slot]->Bytes = ormBytes[slot].data();
                        ormSlots[slot]->Size = ormBytes[slot].size();
                        ormSlots[slot]->Name = ormNames[slot];

                        const uint64_t slotSize = static_cast<uint64_t>(ormBytes[slot].size());
                        for (int shift = 0; shift < 64; shift += 8)
                        {
                            sourceHashBytes.push_back(static_cast<uint8_t>((slotSize >> shift) & 0xffu));
                        }
                        sourceHashBytes.insert(sourceHashBytes.end(), ormBytes[slot].begin(), ormBytes[slot].end());
                    }
                }
                else
                {
                    mainSource.Bytes = inputBytes.data();
                    mainSource.Size = inputBytes.size();
                    mainSource.Name = sourceNameUtf8;
                    sourceHashBytes = inputBytes;
                }

                if (!CookTextureForUsage(mainSource, ormSources, cookParams, textureResult, cookError))
                {
                    error = ToStdString(cookError);
                    return false;
                }
            }
            info.CookElapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - cookStart)
                    .count();

            std::vector<uint8_t> nvtexBytes(textureResult.NvtexBytes.begin(), textureResult.NvtexBytes.end());
            if (!ValidateCookedTexturePayload(nvtexBytes, error))
            {
                return false;
            }

            info.SourceBytes = sourceHashBytes.size();
            reference.Kind = AssetKind::Texture;
            reference.SourceHash = ComputeAssetPackagePayloadHash(sourceHashBytes.data(), sourceHashBytes.size());
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            payload.Bytes = std::move(textureResult.NvtexBytes);
            if (packageInput)
            {
                *packageInput = std::move(nvtexBytes);
            }
            return true;
        }

        bool CookTextureAsset(const CookOptions& options, std::string& error)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if ((!options.InputPath.empty() && !MakeAbsolutePath(options.InputPath, inputPath, error)) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }

            CookedAssetPayload payload;
            TexturePayloadInfo info;
            Core::Container::VariableArray<std::filesystem::path> inputFiles;
            std::vector<uint8_t> nvtexBytes;
            if (!CookTexturePayload(options, inputPath, payload, info, inputFiles, error, &nvtexBytes) ||
                !WriteRawOrTextureAsset(options, packagePath, manifestPath, payload.Reference, nvtexBytes, error))
            {
                return false;
            }

            const auto& textureResult = info.Result;
            std::cerr << "AssetCook wrote texture package=\"" << packagePath.generic_string() << "\" manifest=\""
                      << manifestPath.generic_string() << "\" source_bytes=" << info.SourceBytes
                      << " nvtex_bytes=" << nvtexBytes.size() << " width=" << textureResult.Width
                      << " height=" << textureResult.Height << " mips=" << textureResult.MipCount
                      << " bytes_per_pixel=" << textureResult.BytesPerPixel << "\n";
            if (!options.Usage.empty())
            {
                // 計測の行は機械が拾うので英語のまま標準出力へ出す。時間は元画像の復号から圧縮までのクック分。
                std::cout << "TEXTURE_COOK usage=" << options.Usage << " format=" << textureResult.PixelFormatName
                          << " size=" << textureResult.Width << "x" << textureResult.Height << " ms=" << info.CookElapsedMs
                      << "\n";
            }
            return true;
        }

        bool SameCookOutputPath(const std::filesystem::path& left, const std::filesystem::path& right)
        {
    #if defined(_WIN32)
            // Windowsの通常path比較は大文字小文字を区別しない。未作成fileのaliasも拒否する。
            return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
    #else
            return left == right;
    #endif
        }

        struct SingleCookOutput
        {
            std::filesystem::path Path;
            std::filesystem::file_status Status;
            bool bMissingLinkDirectory = false;
        };

        bool IsMissingCookOutput(const std::error_code& ec)
        {
#if defined(_WIN32)
            // ファイル名やネットワークパスのエラーと区別するため、Windows のエラー番号を直接調べる。
            return ec.category() == std::system_category() &&
                   Core::AssetImport::IsMissingWindowsSettingsFileError(static_cast<uint32_t>(ec.value()));
#else
            return ec == std::errc::no_such_file_or_directory;
#endif
        }

        SingleCookOutput ResolveSingleCookOutput(const std::filesystem::path& path, std::error_code& ec,
                                                  unsigned linkCount = 0, bool bAsParent = false)
        {
            (void)std::filesystem::symlink_status(path, ec);
            if (!ec)
            {
                const auto status = std::filesystem::status(path, ec);
                if (!ec)
                {
                    return {std::filesystem::canonical(path, ec), status};
                }
                if (!IsMissingCookOutput(ec))
                {
                    return {};
                }

                // リンク先が未作成なら、リンクを置いたフォルダを基準に行き先をたどる。
                if (linkCount >= 64)
                {
                    ec = std::make_error_code(std::errc::too_many_symbolic_link_levels);
                    return {};
                }
                const auto target = std::filesystem::read_symlink(path, ec);
                if (ec)
                {
                    return {};
                }
                if (target.empty())
                {
                    ec = std::make_error_code(std::errc::invalid_argument);
                    return {};
                }
                const auto parent = std::filesystem::canonical(path.parent_path(), ec);
                if (ec)
                {
                    return {};
                }
                auto resolved = ResolveSingleCookOutput(parent / target, ec, linkCount + 1);
                // 行き先のルートがない場合も、親として使うリンクの行き先がない場合も書き出せない。
                if (IsMissingCookOutput(ec) || (!ec && bAsParent && !std::filesystem::exists(resolved.Status)))
                {
                    ec.clear();
                    resolved.bMissingLinkDirectory = true;
                }
                return resolved;
            }
            if (!IsMissingCookOutput(ec))
            {
                return {};
            }

            const auto parent = path.parent_path();
            if (parent.empty() || parent == path)
            {
                return {};
            }
            const auto name = path.filename();
#if defined(_WIN32)
            // 親が未作成だと、使えない文字を含む名前でもパスが見つからないと報告される。
            for (const auto ch : name.native())
            {
                if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
                    ch == L'|' || ch == L'?' || ch == L'*')
                {
                    ec = std::make_error_code(std::errc::invalid_argument);
                    return {};
                }
            }
#endif
            // 途中のリンクをたどってから「..」の移動先を決める。
            auto resolved = ResolveSingleCookOutput(parent, ec, linkCount, true);
            if (ec || resolved.bMissingLinkDirectory)
            {
                return resolved;
            }
            // リンク先で未作成でもよいのは最後のファイルだけ。
            if (linkCount != 0 && !std::filesystem::exists(resolved.Status))
            {
                resolved.bMissingLinkDirectory = true;
                return resolved;
            }
            // Windows では親が通常のファイルでも「パスが見つからない」となる。
            if (std::filesystem::exists(resolved.Status) && !std::filesystem::is_directory(resolved.Status))
            {
                ec = std::make_error_code(std::errc::not_a_directory);
                return {};
            }
            if (name == "..")
            {
                resolved.Path = resolved.Path.parent_path();
            }
            else if (!name.empty() && name != ".")
            {
                resolved.Path /= name;
            }
            resolved.Status = std::filesystem::file_status(std::filesystem::file_type::not_found);
            return resolved;
        }

        bool CheckCookOutput(const std::filesystem::path& path, SingleCookOutput& output, std::string& error)
        {
            std::error_code ec;
            output = ResolveSingleCookOutput(path, ec);
            if (ec == std::errc::not_a_directory)
            {
                error = "パスの途中にフォルダでないものがあります。";
            }
            else if (ec)
            {
                error = "出力先の状態を確認できません。";
            }
            else if (output.bMissingLinkDirectory)
            {
                error = "リンク先のフォルダがありません。";
            }
            else if (!output.Path.has_filename())
            {
                error = "出力先にファイル名がありません。";
            }
            else if (std::filesystem::exists(output.Status) && !std::filesystem::is_regular_file(output.Status))
            {
                error = "出力先にフォルダなど通常のファイル以外のものがあります。";
            }
            else
            {
                return true;
            }
            return false;
        }

        bool IsCookOutputParent(const std::filesystem::path& parent, const std::filesystem::path& child)
        {
            auto part = child.begin();
            for (const auto& name : parent)
            {
                if (part == child.end() || !SameCookOutputPath(name, *part))
                {
                    return false;
                }
                ++part;
            }
            return part != child.end();
        }

        bool GuardCookOutputPair(const std::filesystem::path& package, const std::filesystem::path& manifest,
                                 const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                                 bool bSameFile, std::string& error)
        {
            if (!bSameFile && !IsCookOutputParent(package, manifest) && !IsCookOutputParent(manifest, package))
            {
                return true;
            }
            error = "--out の出力先「" + DescribeCookPath(packagePath) + "」と --manifest「" +
                    DescribeCookPath(manifestPath) + "」";
            error += bSameFile ? "が同じファイルを指しています。"
                               : "の一方がもう一方の親フォルダになっています。";
            error += "--out に別のパスを指定してください。";
            return false;
        }

        bool GuardImportSettingsOutput(const std::filesystem::path& output,
                                       const std::filesystem::path& sidecar, std::string& error)
        {
            std::error_code sidecarError, outputError, equivalentError;
            const auto canonicalSidecar = std::filesystem::weakly_canonical(sidecar, sidecarError);
            const auto canonicalOutput = std::filesystem::weakly_canonical(output, outputError);
            if (sidecar.empty() || sidecarError || outputError)
            {
                error = "取り込み設定ファイルまたは出力先のパスを正規化できません。";
                return false;
            }
            const bool bSameFile = std::filesystem::equivalent(output, sidecar, equivalentError);
            if (SameCookOutputPath(canonicalOutput, canonicalSidecar) || (!equivalentError && bSameFile))
            {
                error = "取り込み設定ファイルと同じファイルを出力先に指定できません。";
                return false;
            }
            return true;
        }

        struct ModelPackage
        {
            std::filesystem::path Path;
            Core::Asset::AssetCookedReference Reference;
            Core::Container::VariableArray<uint8_t> Payload;
            Core::Container::VariableArray<uint8_t> PackageBytes;
        };

        void AppendModelCollision(CollisionCookResult& collision, const Core::Asset::AssetCookedReference& reference,
                                  Core::Container::VariableArray<CookedAssetPayload>& payloads)
        {
            if (collision.bRequested)
            {
                payloads.push_back({reference, std::move(collision.Payload)});
            }
        }

        // 本体の後に材質画像を変換順に並べ、衝突形状を最後に追加する。
        bool PrepareModelPayloads(MeshCookResult& mesh, const Core::Asset::AssetCookedReference& collisionReference,
                                  Core::Container::VariableArray<CookedAssetPayload>& payloads, std::string& error)
        {
            using Core::Container::AnsiString;
            payloads.reserve(mesh.EmbeddedImages.size() + 1 + mesh.Collision.bRequested);
            for (const auto& image : mesh.EmbeddedImages)
            {
                const auto bytes = image.GetBytes();
                NorvesLib::Tools::AssetCook::TextureCookResult texture;
                if (image.Payload == MeshImagePayload::RawRgba8)
                {
                    AnsiString reason;
                    if (!CookRgba8ToNvtex(bytes, image.Width, image.Height, image.Format, texture, reason))
                    {
                        error.assign(reason.data(), reason.size());
                        return false;
                    }
                }
                else
                {
                    const auto mime = NorvesLib::Core::Gltf::ProbeEmbeddedImageMime(bytes);
                    if (image.Payload != MeshImagePayload::Encoded ||
                        (mime != NorvesLib::Core::Gltf::DataUriMime::Png &&
                         mime != NorvesLib::Core::Gltf::DataUriMime::Jpeg))
                    {
                        error = "内包画像には PNG または JPEG が必要です。";
                        return false;
                    }
                    if (!NorvesLib::Tools::AssetCook::CookTextureToNvtex(bytes.data(), bytes.size(),
                                                                         image.Format.c_str(),
                                                                         image.LogicalPath.c_str(), texture, error))
                    {
                        return false;
                    }
                }
                Detail::PrintModelTextureReport(image, texture);
                auto& item = payloads.emplace_back();
                item.Bytes.assign(texture.NvtexBytes.begin(), texture.NvtexBytes.end());
                item.Reference.LogicalPath = image.LogicalPath;
                item.Reference.Kind = AssetKind::Texture;
                item.Reference.SourceHash = image.SourceHash;
                // NVMESH材質はpathのみを持ち、TextureAssetResolverがdefault variantを解決する。
                item.Reference.Variant = "default";
                item.Reference.Format = image.Format;
                item.Reference.EntryName = "__texture__";
                item.Reference.EntryType = MakeAssetPackageFourCC('T', 'e', 'x', '0');
                item.Reference.SourceHashHex = FormatAssetHashHex(item.Reference.SourceHash);
                item.Reference.EntryTypeText = FormatAssetPackageFourCCText(item.Reference.EntryType);
            }
            AppendModelCollision(mesh.Collision, collisionReference, payloads);
            return true;
        }

        bool ValidateModelAssetPayload(AssetKind kind, const AssetBlob& blob)
        {
            switch (kind)
            {
            case AssetKind::Model: return ParseCookedMesh(blob).Succeeded();
            case AssetKind::Texture: return ParseCookedTexture(blob).Succeeded();
            case AssetKind::Collision: return Core::Asset::ParseCookedCollision(blob.GetSpan()).Succeeded();
            default: return false;
            }
        }

        bool SameModelFile(const std::filesystem::path& canonicalLeft, const std::filesystem::path& canonicalRight)
        {
            std::error_code ec;
            return SameCookOutputPath(canonicalLeft, canonicalRight) ||
                   (std::filesystem::equivalent(canonicalLeft, canonicalRight, ec) && !ec);
        }

        struct ModelOutputPaths
        {
            std::filesystem::path Manifest;
            Core::Container::VariableArray<std::filesystem::path> Packages;
        };

        void FormatCookOutputError(const std::filesystem::path& output, bool bManifest, std::string& error)
        {
            error = "出力先「" + DescribeCookPath(output) + "」を使えません。" + error;
            error += bManifest ? "--manifest に別のパスを指定してください。"
                               : "--out に別のパスを指定してください。";
        }

        // 書き出しが終わるまでファイルやリンクの参照先が変わらないことを前提にする。
        bool NormalizeAndGuardOutputs(ModelOutputPaths& outputs, AssetKind kind,
                                      Core::Container::Span<const std::filesystem::path> canonicalInputs, std::string& error)
        {
            const auto guard = [&](std::filesystem::path& output, bool bManifest)
            {
                SingleCookOutput resolved;
                if (!CheckCookOutput(output, resolved, error))
                {
                    FormatCookOutputError(output, bManifest, error);
                    return false;
                }
                output = std::move(resolved.Path);
                for (const auto& path : canonicalInputs)
                {
                    if (SameModelFile(output, path))
                    {
                        error = kind == AssetKind::Environment ? "出力先が環境マップの入力ファイルまたは生成元の記録「"
                              : kind == AssetKind::World ? Utf8Text(u8"出力先が入力ファイル「")
                                                         : Utf8Text(u8"出力先がモデルの入力ファイル「");
                        error += DescribeCookPath(path);
                        error += bManifest ? Utf8Text(u8"」と重なっています。--manifest に別のパスを指定してください。")
                                           : Utf8Text(u8"」と重なっています。--out に別のパスを指定してください。");
                        return false;
                    }
                }
                return true;
            };
            if (!guard(outputs.Manifest, true))
            {
                return false;
            }
            for (auto& package : outputs.Packages)
            {
                if (!guard(package, false))
                {
                    return false;
                }
            }
            return true;
        }

        bool NormalizeAndGuardModelOutputs(const std::filesystem::path& inputPath, Core::Container::Span<const uint8_t> source,
                                           ModelOutputPaths& outputs, std::string& error)
        {
            std::error_code ec;
            auto input = std::filesystem::weakly_canonical(inputPath, ec);
            if (ec)
            {
                error = "モデルの入力パスを正規化できません。";
                return false;
            }
            Core::Container::VariableArray<std::filesystem::path> inputs;
            Core::Container::AnsiString reason;
            if (!CollectGltfExternalFilePaths(source, inputPath, inputs, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }
            inputs.push_back(std::move(input));
            return NormalizeAndGuardOutputs(outputs, AssetKind::Model, inputs, error);
        }

        bool GuardGeneratedOutputs(const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                                   AssetKind kind, Core::Container::VariableArray<std::filesystem::path> inputs,
                                   std::string& error)
        {
            std::error_code ec;
            for (auto& path : inputs)
            {
                path = std::filesystem::weakly_canonical(path, ec);
                if (ec)
                {
                    error = kind == AssetKind::Environment ? "環境マップの入力または生成元の記録のパスを正規化できません。"
                          : kind == AssetKind::World ? "入力パスを正規化できません。"
                                                     : "モデルの入力パスを正規化できません。";
                    return false;
                }
            }
            ModelOutputPaths outputs{manifestPath, {packagePath}};
            return NormalizeAndGuardOutputs(outputs, kind, inputs, error);
        }

        using ModelReferences = Core::Container::VariableArray<Core::Asset::AssetCookedReference>;

        // キャッシュの照合に使ったキーだけを対象にする。画像のバリアントは本体にかかわらず default。
        bool CollectReusedProvenance(const CookOptions& options, const std::filesystem::path& manifestPath,
                                     Core::Container::AnsiStringView logicalPath, const ModelCookFingerprint& fingerprint,
                                     const Core::Asset::AssetCookedReference* collision, ModelReferences& updates,
                                     std::string& error)
        {
            if (!options.Provenance.bPresent)
            {
                return true;
            }
            Core::Asset::AssetManifest manifest;
            if (!LoadExistingManifest(manifestPath, manifest, error))
            {
                return false;
            }
            const auto collect = [&](Core::Container::AnsiStringView path, AssetKind kind,
                                     Core::Container::AnsiStringView variant)
            {
                auto resolved = manifest.Resolve(path, kind, variant);
                if (!resolved.ShouldUseCooked())
                {
                    error = "再利用する資産がマニフェストに見つかりません。";
                    return false;
                }
                auto& reference = resolved.Reference;
                if (!reference.bHasProvenance || reference.Provenance != options.Provenance.Value)
                {
                    ApplyCookProvenance(options.Provenance, reference);
                    updates.push_back(std::move(reference));
                }
                return true;
            };
            if (!collect(logicalPath, AssetKind::Model, options.Variant.c_str()))
            {
                return false;
            }
            for (const auto& image : fingerprint.EmbeddedImages)
            {
                if (!collect(image.LogicalPath, AssetKind::Texture, "default"))
                {
                    return false;
                }
            }
            return !collision || collect(collision->LogicalPath, collision->Kind, collision->Variant);
        }

        void ReportProvenanceUpdate(const std::filesystem::path& manifestPath)
        {
            std::cerr << Utf8Text(u8"AssetCook が再利用した資産の生成元の記録を更新しました。 manifest=\"")
                      << DescribeCookPath(manifestPath) << "\"\n";
        }

        bool UpdateReusedProvenance(const CookOptions& options, const std::filesystem::path& manifestPath,
                                    Core::Container::AnsiStringView logicalPath, const ModelCookFingerprint& fingerprint,
                                    const Core::Asset::AssetCookedReference* collision, std::string& error)
        {
            ModelReferences updates;
            if (!CollectReusedProvenance(options, manifestPath, logicalPath, fingerprint, collision, updates, error))
            {
                return false;
            }
            if (updates.empty())
            {
                return true;
            }
            Core::Container::AnsiString manifestJson;
            if (!BuildMergedManifestJson(manifestPath, updates, manifestJson, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }
            ReportProvenanceUpdate(manifestPath);
            return true;
        }

        bool MakeModelImagePackagePath(const std::filesystem::path& packagePath, uint64_t imageIndex,
                                       std::filesystem::path& path)
        {
            char indexText[32] = {};
            const auto converted = std::to_chars(indexText, indexText + sizeof(indexText), imageIndex);
            if (converted.ec != std::errc{})
            {
                return false;
            }
            Core::Container::AnsiString filename(packagePath.filename().generic_string().c_str());
            filename += ".img";
            filename.append(indexText, static_cast<size_t>(converted.ptr - indexText));
            filename += ".nvpkg";
            path = packagePath.parent_path() / std::filesystem::path(filename.begin(), filename.end());
            return true;
        }

        // 衝突だけを更新するときはモデルと画像を既存の参照として保護する。
        bool WriteModelPackages(const std::filesystem::path& inputPath, const std::filesystem::path& packagePath,
                                const std::filesystem::path& manifestPath, const std::filesystem::path* sidecar,
                                Core::Container::VariableArray<CookedAssetPayload>& payloads,
                                Core::Container::Span<const MeshEmbeddedImage> images,
                                const Core::Asset::AssetCookedReference* removedCollision,
                                Core::Container::Span<const uint8_t> source, const CookOptions& options,
                                std::string& error, ModelReferences references = {})
        {
            using Core::Container::AnsiString;
            using Core::Container::VariableArray;
            const bool bUpdatedProvenance = !references.empty();
            VariableArray<ModelPackage> pending;
            pending.reserve(payloads.size());
            size_t imageIndex = 0;
            for (auto& payload : payloads)
            {
                auto& item = pending.emplace_back();
                item.Reference = std::move(payload.Reference);
                item.Payload = std::move(payload.Bytes);
                if (item.Reference.Kind == AssetKind::Texture)
                {
                    const auto& image = images[imageIndex++];
                    if (!MakeModelImagePackagePath(packagePath, image.ImageIndex, item.Path))
                    {
                        error = "内包画像の番号を文字列に変換できません。";
                        return false;
                    }
                }
                else
                {
                    item.Path = item.Reference.Kind == AssetKind::Collision ? MakeModelCollisionPackagePath(packagePath) : packagePath;
                }
            }

            ModelOutputPaths outputs{manifestPath, {}};
            outputs.Packages.reserve(pending.size());
            for (const auto& item : pending)
            {
                outputs.Packages.push_back(item.Path);
            }
            // 生成モデルはメッシュの生成直後に入力と照合済み。ここでは出力同士の比較用にパスを正規化する。
            const bool bValidOutputs = options.Generate.empty()
                ? NormalizeAndGuardModelOutputs(inputPath, source, outputs, error)
                : NormalizeAndGuardOutputs(outputs, AssetKind::Model, {}, error);
            if (!bValidOutputs)
            {
                return false;
            }
            for (size_t index = 0; index < pending.size(); ++index)
            {
                if (sidecar && !GuardImportSettingsOutput(pending[index].Path, *sidecar, error))
                {
                    return false;
                }
                const auto& path = outputs.Packages[index];
                if (options.Provenance.bFilePresent && SameModelFile(path, options.Provenance.FilePath))
                {
                    error = "生成元の記録ファイルと同じファイルをパッケージの出力先に指定できません。";
                    return false;
                }
                if (!GuardCookOutputPair(path, outputs.Manifest, pending[index].Path, manifestPath,
                                         SameModelFile(path, outputs.Manifest), error))
                {
                    return false;
                }
                for (size_t previous = 0; previous < index; ++previous)
                {
                    if (SameModelFile(outputs.Packages[previous], path))
                    {
                        error = "複数のパッケージの出力先が重なっています。";
                        return false;
                    }
                }
            }
            references.reserve(references.size() + pending.size());
            for (auto& item : pending)
            {
                auto& reference = item.Reference;
                if (!MakeSkeletalCookedPackageManifestPath(item.Path, manifestPath.parent_path(), reference.CookedPackage, error) ||
                    !BuildSingleSkeletalEntryPackage(reference.EntryName, reference.EntryType, item.Payload,
                        item.PackageBytes, reference.CookedHash, error))
                {
                    return false;
                }
                reference.CookedHashHex = FormatAssetHashHex(reference.CookedHash);
                NorvesLib::FileStream::Package package;
                NorvesLib::FileStream::PackageEntry entry;
                if (!package.LoadFromMemory({item.PackageBytes.data(), item.PackageBytes.size()}) ||
                    !package.FindEntry(reference.EntryName, reference.EntryType, entry) || entry.PayloadHash != reference.CookedHash)
                {
                    error = "生成したパッケージの検証に失敗しました。";
                    return false;
                }
                const auto blob = package.OpenEntry(entry);
                if (!blob.IsValid() || !CompareSkeletalBytes(blob.GetData(), blob.GetSize(), item.Payload) ||
                    !ValidateModelAssetPayload(reference.Kind, blob))
                {
                    error = "生成したパッケージの内容が不正です。";
                    return false;
                }
                ApplyCookProvenance(options.Provenance, reference);
                references.push_back(reference);
            }
            AnsiString manifestJson;
            if (!BuildMergedManifestJson(manifestPath, references, manifestJson, error, removedCollision))
            {
                return false;
            }
            AssetSystem system{AnsiString(manifestPath.parent_path().generic_string().c_str())};
            const AnsiString sourceName(manifestPath.generic_string().c_str());
            if (!system.LoadManifestFromJsonText(ToCoreString(manifestJson), sourceName))
            {
                error = "生成したマニフェストの検証に失敗しました。";
                return false;
            }
            // 保持した別keyのbacking packageを単一entry出力で上書きしない。
            for (size_t index = 0; index < system.GetAssetCount(); ++index)
            {
                const auto& retained = system.GetAssetReference(index);
                const bool bIncoming = std::any_of(pending.begin(), pending.end(), [&](const auto& item)
                {
                    return HasSameManifestKey(retained, item.Reference);
                });
                if (bIncoming)
                {
                    continue;
                }
                const auto retainedPath = manifestPath.parent_path() /
                    std::filesystem::path(retained.CookedPackage.begin(), retained.CookedPackage.end());
                std::error_code pathError;
                const auto canonicalRetained = std::filesystem::weakly_canonical(retainedPath, pathError);
                if (pathError)
                {
                    error = "既存の資産のパッケージのパスを正規化できません。";
                    return false;
                }
                for (const auto& path : outputs.Packages)
                {
                    if (SameModelFile(canonicalRetained, path))
                    {
                        error = "パッケージの出力先を別の資産が参照しています。";
                        return false;
                    }
                }
            }
            for (const auto& item : pending)
            {
                if (!WriteSkeletalBinaryFile(item.Path, item.PackageBytes, error))
                {
                    return false;
                }
            }
            for (const auto& item : pending)
            {
                const auto& reference = item.Reference;
                const auto resolved = system.ResolveAsset(reference.LogicalPath, reference.Kind, reference.Variant);
                if (!resolved.Succeeded() || resolved.Status != AssetResolveStatus::SuccessCooked || !resolved.UsedCooked() ||
                    !CompareSkeletalBytes(resolved.Blob.GetData(), resolved.Blob.GetSize(), item.Payload))
                {
                    error = "書き出した資産をマニフェストから正しく読み込めません。";
                    return false;
                }
            }
            // package群を実際に解決できてからmanifestを1回だけ書く。multi-file transactionではない。
            if (!WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }
            if (bUpdatedProvenance)
            {
                ReportProvenanceUpdate(manifestPath);
            }
            return true;
        }

        void PrintSkeletalImportReport(const NorvesLib::Tools::AssetCook::SkeletalImportReportInput& input)
        {
            const auto json = NorvesLib::Tools::AssetCook::BuildSkeletalImportReport(input);
            if (json.bValid)
            {
                std::cerr << "import_report=";
                std::cerr.write(json.Bytes, static_cast<std::streamsize>(json.Size));
                std::cerr << "\n";
            }
            else std::cerr << "\xe9\xaa\xa8\xe6\xa0\xbc\x49\x6d\x70\x6f\x72\x74\x52\x65\x70\x6f\x72\x74\xe3\x81\xae\xe6\xb8\xac\xe5\xae\x9a\xe5\x80\xa4\xe3\x81\x8c\xe4\xb8\x8d\xe6\xad\xa3\xe3\x81\xa7\xe3\x81\x99\x0a";
        }

        void ReportCollisionCook(const CollisionCookResult& collision, SkeletalCookDiagnostics* diagnostics,
                                 const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath)
        {
            if (diagnostics)
            {
                diagnostics->bHasCollision = collision.bRequested;
                diagnostics->Collision = collision.Report;
            }
            if (collision.bRequested)
            {
                std::cerr << Utf8Text(u8"AssetCook が衝突形状を書き出しました。 package=\"")
                          << MakeModelCollisionPackagePath(packagePath).generic_string()
                          << "\" manifest=\"" << manifestPath.generic_string()
                          << "\" shapes=" << collision.Report.Shapes.size() << "\n";
            }
        }

        void ReportRemovedCollision(const Core::Asset::AssetCookedReference& reference)
        {
            std::cerr << Utf8Text(u8"AssetCook が古い衝突形状の登録を削除しました。 logical_path=\"")
                      << ToStdString(reference.LogicalPath) << "\"\n";
        }

        bool CheckModelManifestProvenance(const std::filesystem::path& manifestPath,
            const Core::Container::AnsiString& provenanceError, std::string& error)
        {
            if (!provenanceError.empty())
            {
                error = Utf8Text(u8"既存のマニフェストの生成元・ライセンスの記録が不正です。 ");
                error += DescribeCookPath(manifestPath);
                error += ": ";
                error += ToStdString(provenanceError);
                return false;
            }
            return true;
        }

        bool FingerprintModelInput(const CookOptions& options, const std::filesystem::path& inputPath,
                                   Core::Container::Span<const uint8_t> source, Core::Container::AnsiStringView logicalPath,
                                   ModelCookFingerprint& fingerprint, Core::Container::AnsiString& error,
                                   const ClipOptimizeCookOptions* clipOptimize = nullptr)
        {
            const auto* decode = IsSupportedSkeletalCookFormat(options.Format) ? &options.SkeletalImport.Decode : nullptr;
            return FingerprintModelCookSourceNativePath(source.data(), source.size(), options.Format.c_str(), inputPath,
                                                        logicalPath, fingerprint, error, &options.ImportSettings, decode,
                                                        clipOptimize);
        }

        // 計画が得られないときは、入力から派生パッケージの出力先を求め直す。
        void DiagnoseMissingModelLinkDirectory(const SingleAssetCookRequest& request, Core::Container::AnsiString& outError)
        {
            try
            {
                SingleAssetCookRequest normalized;
                Core::Container::AnsiString reason;
                Core::Container::VariableArray<uint8_t> source;
                std::string error;
                if (!NormalizeCacheCookRequest(request, normalized, reason) ||
                    !std::filesystem::is_regular_file(normalized.InputPath) ||
                    !ReadSkeletalBinaryFile(normalized.InputPath, source, error))
                {
                    return;
                }
                ModelCookFingerprint fingerprint;
                const auto options = MakeLegacyCookOptions(normalized);
                if (!FingerprintModelInput(options, normalized.InputPath, source, normalized.LogicalPath, fingerprint, reason))
                {
                    return;
                }

                const auto diagnose = [&](const std::filesystem::path& path)
                {
                    SingleCookOutput output;
                    if (CheckCookOutput(path, output, error) || !output.bMissingLinkDirectory)
                    {
                        return false;
                    }
                    FormatCookOutputError(path, false, error);
                    outError = error;
                    return true;
                };
                for (const auto& image : fingerprint.EmbeddedImages)
                {
                    std::filesystem::path path;
                    if (!MakeModelImagePackagePath(normalized.PackagePath, image.ImageIndex, path) || diagnose(path))
                    {
                        return;
                    }
                }
                if (fingerprint.bHasCollision)
                {
                    diagnose(MakeModelCollisionPackagePath(normalized.PackagePath));
                }
            }
            catch (const std::exception&)
            {
                // 派生パスを確認できないときは、計画を作れなかった理由をそのまま返す。
            }
        }

        bool TrySkipModelCook(const CookOptions& options, const std::filesystem::path& inputPath,
            const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
            NorvesLib::Core::Container::Span<const uint8_t> source,
            NorvesLib::Core::Container::AnsiStringView logicalPath,
            NorvesLib::Core::Container::AnsiStringView entryName, ModelCookFingerprint& fingerprint,
            bool& bSkipped, std::string& error)
        {
            bSkipped=false;
            // レポートは省略された測定値を復元できないため、指定時は必ず再調理する。
            // マニフェストの照合では材質の参照先を比べないため、外部画像の参照指定時は必ず焼き直す。
            if (!options.bSkipIfUnchanged || options.ImportSettings.bReferenceExternalModelImages ||
                (options.ClipOptimize.bEnabled && !options.ClipOptimize.ReportPath.empty()))
            {
                return true;
            }
            NorvesLib::Core::Container::AnsiString fingerprintError;
            if (!FingerprintModelInput(options, inputPath, source, logicalPath, fingerprint, fingerprintError,
                                       &options.ClipOptimize))
            {
                error.assign(fingerprintError.data(),fingerprintError.size());
                return false;
            }
            if (fingerprint.bHasImportSettings)
            {
                const auto& sidecar = fingerprint.ImportSettingsPath;
                if (!GuardImportSettingsOutput(packagePath,sidecar,error) || !GuardImportSettingsOutput(manifestPath,sidecar,error))
                {
                    return false;
                }
            }
            Core::Container::AnsiString provenanceError;
            bSkipped=NorvesLib::Tools::AssetCook::IsModelCookCacheCurrent(manifestPath,packagePath,
                logicalPath,options.Variant.c_str(),options.Format.c_str(),entryName,fingerprint,provenanceError);
            if (!CheckModelManifestProvenance(manifestPath, provenanceError, error))
            {
                return false;
            }
            if (bSkipped)
            {
                WarnDuplicateMeshMaterials(logicalPath, fingerprint.DuplicateMaterialNameGroups,
                                           fingerprint.FirstDuplicateMaterialIndex,
                                           fingerprint.SecondDuplicateMaterialIndex);
                std::cout << "sidecar: " << (fingerprint.bHasImportSettings ? DescribeCookPath(fingerprint.ImportSettingsPath) : "none")
                    << " settings_hash=" << ToStdString(FormatAssetHashHex(fingerprint.ImportSettingsHash)) << "\n";
                if (NorvesLib::Tools::AssetCook::IsSupportedSkeletalCookFormat(options.Format))
                {
                    NorvesLib::Tools::AssetCook::SkeletalImportReportInput report;
                    report.Outcome = NorvesLib::Tools::AssetCook::SkeletalImportOutcome::CacheHit;
                    report.SourceHash = fingerprint.SourceHash;
                    report.Options = options.SkeletalImport.Decode;
                    PrintSkeletalImportReport(report);
                }
                std::cout << "AssetCook skipped unchanged model source_hash=" << ToStdString(FormatAssetHashHex(fingerprint.SourceHash)) << "\n";
            }
            return true;
        }

        void ReportModelCook(const MeshCookResult& meshResult, SkeletalCookDiagnostics* outDiagnostics,
                             const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                             size_t sourceSize, size_t meshSize)
        {
            if (meshResult.EmbeddedImages.empty())
            {
                std::cerr << Utf8Text(u8"AssetCook がモデルを書き出しました。 package=\"") << packagePath.generic_string()
                          << "\" manifest=\"" << manifestPath.generic_string()
                          << "\" source_bytes=" << sourceSize
                          << " nvmesh_bytes=" << meshSize
                          << " vertices=" << meshResult.VertexCount
                          << " indices=" << meshResult.IndexCount
                          << " clusters=" << meshResult.ClusterCount
                          << "\n";
            }
            else
            {
                std::cerr << Utf8Text(u8"AssetCook が画像を含むモデルを書き出しました。 package=\"") << packagePath.generic_string()
                          << "\" manifest=\"" << manifestPath.generic_string()
                          << "\" textures=" << meshResult.EmbeddedImages.size()
                          << " vertices=" << meshResult.VertexCount << " indices=" << meshResult.IndexCount << "\n";
            }
            ReportCollisionCook(meshResult.Collision, outDiagnostics, packagePath, manifestPath);
            if (outDiagnostics)
            {
                outDiagnostics->bMeshRepaired = meshResult.bRepaired;
                outDiagnostics->MeshRepair = meshResult.Repair;
                outDiagnostics->bMeshSimplified = meshResult.bSimplified;
                outDiagnostics->MeshSimplify = meshResult.Simplify;
            }
            if (meshResult.FormatMajor == 1)
            {
                // LOD
                // の階層を焼いた時間(溶接・クラスタ化・簡略化の繰り返し・書き出し・自己検証)の記録
                std::cerr << "MESH_COOK dag_levels=" << meshResult.LODLevelCount
                          << " clusters=" << meshResult.ClusterCount << " ms=" << meshResult.DagMilliseconds
                          << " rejected_groups=" << meshResult.DagRejectedGroups << "\n";
                // ページの詰め方(NVMESH v1.1)。根のページ(常駐)も含めて全ページが
                // 128 KiB 以下
                std::cerr << "MESH_COOK_PAGES pages=" << meshResult.PageCount
                          << " root_pages=" << meshResult.RootPageCount
                          << " root_page_bytes=" << meshResult.RootPageBytes
                          << " root_page_clusters=" << meshResult.RootPageClusterCount
                          << " root_min_level=" << meshResult.RootPageMinLODLevel
                          << " max_page_bytes=" << meshResult.MaxPageBytes
                          << " max_group_bytes=" << meshResult.LargestGroupBytes << "\n";
            }
        }

        // モデル全体の出力時は変換結果を、衝突だけの更新時は入力から求めたハッシュと画像一覧を照合する。
        template<class Model>
        bool ValidateModelPlan(const CookPreparedPlan& plan, const Model& model,
                               const Core::Asset::AssetCookedReference* collision, std::string& error)
        {
            Core::Container::AnsiString reason;
            if (!ValidateCookOutputSet({&plan, 1}, {}, reason) || plan.Outputs.empty() ||
                model.SourceHash != plan.Outputs[0].ExpectedIdentity.SourceHash ||
                model.EmbeddedImages.size() + 1 + (collision != nullptr) != plan.Outputs.size())
            {
                error = "NVMESH v1 の出力前に入力または出力の一覧が変わりました。";
                error.append(reason.data(), reason.size());
                return false;
            }
            for (size_t i = 0; i < model.EmbeddedImages.size(); ++i)
            {
                const auto& actual = model.EmbeddedImages[i];
                const auto& expected = plan.Outputs[i + 1].ExpectedIdentity;
                if (actual.LogicalPath != expected.LogicalPath || actual.Format != expected.Format ||
                    actual.SourceHash != expected.SourceHash)
                {
                    error = "NVMESH v1 の内包画像が出力計画と一致しません。";
                    return false;
                }
            }
            if (collision)
            {
                const auto& expected = plan.Outputs.back().ExpectedIdentity;
                if (!HasSameManifestKey(*collision, expected) || collision->Format != expected.Format ||
                    collision->SourceHash != expected.SourceHash)
                {
                    error = "衝突形状の出力が計画と一致しません。";
                    return false;
                }
            }
            return true;
        }

        bool CookMeshPayload(const CookOptions& options, const std::filesystem::path& inputPath,
                             Core::Container::Span<const uint8_t> inputBytes, CookedAssetPayload& model,
                             MeshCookResult& meshResult, Core::Asset::AssetCookedReference& collisionReference,
                             std::string& error)
        {
            auto& reference = model.Reference;
            const auto& logicalPath = reference.LogicalPath;
            NorvesLib::Core::Container::AnsiString meshError;
            // 手続き生成の terrain-tile は入力のバイト列を使わず、高さ場の関数から区画を作る。
            // terrain-tile:dem は入力が DEM の格子の記述、terrain-tile:nvtrn は NVTRN または地形 spec。
            uint32_t terrainTileX = 0;
            uint32_t terrainTileZ = 0;
            TerrainTileSource terrainSource = TerrainTileSource::Procedural;
            const bool bTerrainTile =
                TryParseTerrainTileGenerate(NorvesLib::Core::Container::AnsiStringView(options.Generate), terrainTileX,
                                            terrainTileZ, terrainSource);
            namespace TerrainFormat = Core::Asset::CookedTerrainFormatV0;
            CookProvenanceSourceGuard guard;
            if (!options.Provenance.SourceHashHex.empty() && bTerrainTile &&
                (terrainSource == TerrainTileSource::Nvtrn || terrainSource == TerrainTileSource::NvtrnOuter ||
                 terrainSource == TerrainTileSource::NvtrnHoleLid) &&
                (inputBytes.size() < TerrainFormat::MagicSize ||
                 std::memcmp(inputBytes.data(), TerrainFormat::Magic, TerrainFormat::MagicSize) != 0) &&
                !guard.Open(options.Provenance, inputPath, meshError))
            {
                error = ToStdString(meshError);
                return false;
            }
            const bool bCooked =
                options.Generate == "displaced-sphere"
                    ? CookDisplacedSphereToNvmesh(inputBytes.data(), inputBytes.size(), options.Format, logicalPath,
                                                  meshResult, meshError, options.FallbackMinTriangles,
                                                  options.DagRootMaxClusters)
                : bTerrainTile && terrainSource == TerrainTileSource::NvtrnHoleLid
                    ? CookTerrainNvtrnHoleLidToNvmesh(inputBytes.data(), inputBytes.size(), inputPath, terrainTileX,
                        options.Format, logicalPath, meshResult, meshError, options.FallbackMinTriangles,
                        options.DagRootMaxClusters)
                : bTerrainTile && terrainSource == TerrainTileSource::NvtrnOuter
                    ? CookTerrainNvtrnOuterTileToNvmesh(inputBytes.data(), inputBytes.size(), inputPath, terrainTileX,
                        terrainTileZ, options.Format, logicalPath, meshResult, meshError,
                        options.FallbackMinTriangles, options.DagRootMaxClusters)
                : bTerrainTile && terrainSource == TerrainTileSource::Nvtrn
                    ? CookTerrainNvtrnTileToNvmesh(inputBytes.data(), inputBytes.size(), inputPath, terrainTileX,
                                                   terrainTileZ, options.Format, logicalPath, meshResult, meshError,
                                                   options.FallbackMinTriangles, options.DagRootMaxClusters)
                : bTerrainTile && terrainSource == TerrainTileSource::Dem
                    ? CookTerrainDemTileToNvmesh(inputBytes.data(), inputBytes.size(), terrainTileX, terrainTileZ,
                                                 options.Format, logicalPath, meshResult, meshError,
                                                 options.FallbackMinTriangles, options.DagRootMaxClusters,
                                                 !IsTerrainTileCliffDetailOffGenerate(
                                                     NorvesLib::Core::Container::AnsiStringView(options.Generate)))
                : bTerrainTile
                    ? CookTerrainTileToNvmesh(terrainTileX, terrainTileZ, options.Format, logicalPath, meshResult,
                                              meshError, options.FallbackMinTriangles, options.DagRootMaxClusters)
                    : CookGltfToNvmeshNativePath(inputBytes.data(), inputBytes.size(), options.Format, inputPath,
                                                 logicalPath, meshResult, meshError, &options.ImportSettings,
                                                 options.FallbackMinTriangles, options.DagRootMaxClusters);
            guard.Close();
            if (!bCooked)
            {
                error = ToStdString(meshError);
                return false;
            }

            reference.Kind = AssetKind::Model;
            reference.SourceHash = meshResult.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.CookedVersion = meshResult.VersionMajor;
            model.Bytes = std::move(meshResult.NvmeshBytes);
            collisionReference = MakeModelCollisionReference(logicalPath, reference.Variant, meshResult.Collision.SourceHash);
            return true;
        }

        void WarnModelMaterials(Core::Container::AnsiStringView logicalPath, const MeshCookResult& meshResult)
        {
            WarnDuplicateMeshMaterials(logicalPath, meshResult.DuplicateMaterialNameGroups,
                                       meshResult.FirstDuplicateMaterialIndex, meshResult.SecondDuplicateMaterialIndex);
        }

        bool CookModelAsset(const CookOptions& options, std::string& error, SkeletalCookDiagnostics* outDiagnostics,
                            const CookPreparedPlan* guardedV1 = nullptr)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }

            std::vector<uint8_t> inputBytes;
            Core::Container::VariableArray<CookedAssetPayload> payloads;
            auto& model = payloads.emplace_back();
            if (!ReadBinaryFile(inputPath, inputBytes, error) ||
                !VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error) ||
                !PrepareAssetReference(options, model.Reference, error))
            {
                return false;
            }
            const auto logicalPath = ToStdString(model.Reference.LogicalPath);
            const auto entryName = ToStdString(model.Reference.EntryName);
            const auto entryType = model.Reference.EntryType;
            const auto entryTypeText = ToStdString(model.Reference.EntryTypeText);

            ModelCookFingerprint fingerprint;
            bool bSkipped=false;
            if (!TrySkipModelCook(options,inputPath,packagePath,manifestPath,{inputBytes.data(),inputBytes.size()},
                logicalPath,entryName,fingerprint,bSkipped,error))
            {
                return false;
            }
            if (bSkipped)
            {
                const auto reference = MakeModelCollisionReference(logicalPath, options.Variant.c_str(),
                                                                   fingerprint.CollisionSourceHash);
                Core::Container::AnsiString provenanceError;
                const bool bCollisionCurrent = IsModelCollisionCacheCurrent(manifestPath, packagePath, reference,
                    fingerprint.bHasCollision, provenanceError);
                if (!CheckModelManifestProvenance(manifestPath, provenanceError, error))
                {
                    return false;
                }
                if (bCollisionCurrent)
                {
                    return UpdateReusedProvenance(options, manifestPath, logicalPath, fingerprint,
                                                  fingerprint.bHasCollision ? &reference : nullptr, error);
                }
                CollisionCookResult collision;
                if (fingerprint.bHasCollision)
                {
                    Core::Container::AnsiString collisionError;
                    if (!CookGltfCollisionNativePath(inputBytes.data(), inputBytes.size(), options.Format, inputPath,
                                                     logicalPath, collision, collisionError, &options.ImportSettings))
                    {
                        error = ToStdString(collisionError);
                        return false;
                    }
                    if (!collision.bRequested || collision.SourceHash != reference.SourceHash)
                    {
                        error = "衝突形状の出力前に入力または取り込み設定が変わりました。";
                        return false;
                    }
                }
                if (guardedV1 && !ValidateModelPlan(*guardedV1, fingerprint, collision.bRequested ? &reference : nullptr, error))
                {
                    return false;
                }
                payloads.clear();
                AppendModelCollision(collision, reference, payloads);
                const auto* sidecar = fingerprint.bHasImportSettings ? &fingerprint.ImportSettingsPath : nullptr;
                ModelReferences updates;
                if (!CollectReusedProvenance(options, manifestPath, logicalPath, fingerprint, nullptr, updates, error) ||
                    !WriteModelPackages(inputPath, packagePath, manifestPath, sidecar, payloads, {},
                                        collision.bRequested ? nullptr : &reference, inputBytes, options, error,
                                        std::move(updates)))
                {
                    return false;
                }
                ReportCollisionCook(collision, outDiagnostics, packagePath, manifestPath);
                if (!collision.bRequested)
                {
                    ReportRemovedCollision(reference);
                }
                return true;
            }

            MeshCookResult meshResult;
            Core::Asset::AssetCookedReference collisionReference;
            if (!CookMeshPayload(options, inputPath, inputBytes, model, meshResult, collisionReference, error))
            {
                return false;
            }
            if (!options.Generate.empty())
            {
                meshResult.InputFiles.push_back(inputPath);
                if (!GuardGeneratedOutputs(packagePath, manifestPath, AssetKind::Model, std::move(meshResult.InputFiles), error))
                {
                    return false;
                }
            }
            const size_t meshSize = model.Bytes.size();
            const auto& collision = meshResult.Collision;
            if (guardedV1 && !ValidateModelPlan(*guardedV1, meshResult, collision.bRequested ? &collisionReference : nullptr, error))
            {
                return false;
            }
            WarnModelMaterials(logicalPath, meshResult);
            if (meshResult.bHasImportSettings)
            {
                const auto& sidecar = meshResult.ImportSettingsPath;
                if (!GuardImportSettingsOutput(packagePath, sidecar, error) ||
                    !GuardImportSettingsOutput(manifestPath, sidecar, error))
                {
                    return false;
                }
            }

            std::cout << "sidecar: " << (meshResult.bHasImportSettings ? DescribeCookPath(meshResult.ImportSettingsPath) : "none")
                      << " settings_hash=" << ToStdString(FormatAssetHashHex(meshResult.ImportSettingsHash)) << "\n";

            Core::Container::AnsiString provenanceError;
            const bool bRemoveCollision = !collision.bRequested &&
                !IsModelCollisionCacheCurrent(manifestPath, packagePath, collisionReference, false, provenanceError);
            if (!CheckModelManifestProvenance(manifestPath, provenanceError, error))
            {
                return false;
            }
            if (!meshResult.EmbeddedImages.empty() || collision.bRequested || bRemoveCollision)
            {
                const auto* sidecar = meshResult.bHasImportSettings ? &meshResult.ImportSettingsPath : nullptr;
                if (!PrepareModelPayloads(meshResult, collisionReference, payloads, error) ||
                    !WriteModelPackages(inputPath, packagePath, manifestPath, sidecar, payloads, meshResult.EmbeddedImages,
                                        collision.bRequested ? nullptr : &collisionReference, inputBytes, options, error))
                {
                    return false;
                }
                ReportModelCook(meshResult, outDiagnostics, packagePath, manifestPath, inputBytes.size(), meshSize);
                if (bRemoveCollision)
                {
                    ReportRemovedCollision(collisionReference);
                }
                return true;
            }

            if (options.Generate.empty())
            {
                ModelOutputPaths outputs{manifestPath, {packagePath}};
                if (!NormalizeAndGuardModelOutputs(inputPath, inputBytes, outputs, error))
                {
                    return false;
                }
            }

            // パッケージの書き出しに合わせてメッシュのバイト列を変換する。
            const std::vector<uint8_t> nvmeshBytes(model.Bytes.begin(), model.Bytes.end());
            if (!ValidateCookedMeshPayload(nvmeshBytes, error))
            {
                return false;
            }

            const std::filesystem::path manifestParent = manifestPath.parent_path();
            std::string cookedPackagePath;
            if (!MakeCookedPackageManifestPath(packagePath, manifestParent, cookedPackagePath, error))
            {
                return false;
            }

            uint64_t cookedHash = 0;
            std::vector<uint8_t> packageBytes;
            if (!BuildSingleEntryPackage(entryName,
                                         entryType,
                                         nvmeshBytes,
                                         packageBytes,
                                         cookedHash,
                                         error))
            {
                return false;
            }

            // 入力のハッシュには glTF が読み込んだ外部バッファも含む。
            const uint64_t sourceHash = model.Reference.SourceHash;
            std::string manifestJson;
            if (!BuildManifestJson(logicalPath,
                                   options.Kind,
                                   sourceHash,
                                   options.Variant,
                                   options.Format,
                                   cookedPackagePath,
                                   entryName,
                                   entryTypeText,
                                   cookedHash,
                                   manifestJson,
                                   error,
                                   options.Provenance.bPresent ? &options.Provenance.Value : nullptr))
            {
                return false;
            }

            if (!WriteBinaryFile(packagePath, packageBytes, error) ||
                !WriteTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }

            if (!ValidateCookedMeshPackageOutput(packagePath,
                                                 entryName,
                                                 entryType,
                                                 nvmeshBytes,
                                                 error) ||
                !ValidateManifestOutput(manifestPath, manifestJson, error) ||
                !ValidateAssetSystemOutput(manifestPath,
                                           manifestJson,
                                           logicalPath,
                                           AssetKind::Model,
                                           options.Variant,
                                           nvmeshBytes,
                                           error))
            {
                return false;
            }

            ReportModelCook(meshResult, outDiagnostics, packagePath, manifestPath, inputBytes.size(), meshSize);
            return true;
        }

        bool GuardClipReport(const CookOptions& options, const std::filesystem::path& inputPath,
                             const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                             std::string& error)
        {
            if (!options.ClipOptimize.bEnabled || options.ClipOptimize.ReportPath.empty()) return true;
            std::error_code reportError;
            const auto report = std::filesystem::weakly_canonical(options.ClipOptimize.ReportPath, reportError);
            if (reportError)
            {
                error = Utf8Text(u8"クリップ最適化レポートのパスを確認できません");
                return false;
            }
            const auto safe = [&](const std::filesystem::path& path)
            {
                std::error_code pathError, equivalentError;
                const auto canonical = std::filesystem::weakly_canonical(path, pathError);
                if (pathError) return false;
                const bool equivalent = std::filesystem::equivalent(report, canonical, equivalentError);
                return !SameCookOutputPath(report, canonical) && (equivalentError || !equivalent);
            };
            const auto reject = [&]()
            {
                error = Utf8Text(u8"クリップ最適化レポートは cook の入力や出力と同じファイルにできません");
                return false;
            };
            if (!safe(inputPath) || !safe(packagePath) || !safe(manifestPath)) return reject();

            return true;
        }

        bool PrepareSkeletalReference(const CookOptions& options, Core::Asset::AssetCookedReference& reference,
                                      std::string& error)
        {
            reference.Kind = AssetKind::Model;
            reference.Variant = options.Variant.c_str();
            reference.Format = options.Format.c_str();
            reference.EntryType = Core::Asset::CookedSkeletalFormatV0::EntryType;
            reference.EntryTypeText = FormatAssetPackageFourCCText(reference.EntryType);
            return NormalizeSkeletalManifestPath(options.LogicalPath.c_str(), reference.LogicalPath, error) &&
                   NormalizeSkeletalManifestPath(options.EntryName.c_str(), reference.EntryName, error) &&
                   ValidateSkeletalAsciiField(reference.Variant, error) &&
                   ValidateSkeletalAsciiField(reference.Format, error);
        }

        bool CookSkeletalModelPayload(const CookOptions& options, const std::filesystem::path& inputPath,
                                      Core::Container::Span<const uint8_t> inputBytes,
                                      SkeletalCookResult& skeletalResult, SkeletalCookDiagnostics& diagnostics,
                                      std::string& error)
        {
            Core::Container::AnsiString skeletalError;
            const bool bCooked = CookGltfToNvskelNativePath(inputBytes.data(), inputBytes.size(), options.Format,
                inputPath, skeletalResult, skeletalError, &options.ImportSettings, &options.SkeletalImport.Decode,
                &diagnostics, &options.ClipOptimize);
            SkeletalImportReportInput report;
            report.Outcome = bCooked ? SkeletalImportOutcome::PayloadReady : SkeletalImportOutcome::Failed;
            report.SourceHash = bCooked ? skeletalResult.SourceHash : 0;
            report.Options = options.SkeletalImport.Decode;
            report.Diagnostics = diagnostics;
            PrintSkeletalImportReport(report);
            if (!bCooked)
            {
                error.assign(skeletalError.data(), skeletalError.size());
            }
            return bCooked;
        }

        bool FinishSkeletalPayload(SkeletalCookResult& skeletalResult, CookedAssetPayload& payload, std::string& error)
        {
            auto& reference = payload.Reference;
            if (!ValidateCookedSkeletalPayload(skeletalResult.NvskelBytes, error))
            {
                return false;
            }

            reference.SourceHash = skeletalResult.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.bHasSkeletalMetadata = true;
            reference.SkeletalMetadata = {
                .VertexCount = skeletalResult.VertexCount,
                .IndexCount = skeletalResult.IndexCount,
                .JointCount = skeletalResult.JointCount,
                .ClipCount = skeletalResult.ClipCount,
                .bHasSubmeshCounts = true,
                .SubmeshCount = skeletalResult.SubmeshCount,
                .MaterialSlotCount = skeletalResult.MaterialSlotCount,
            };
            payload.Bytes = std::move(skeletalResult.NvskelBytes);
            return true;
        }

        void ReportSkeletalWarnings(const CookOptions& options, const SkeletalCookResult& skeletalResult)
        {
            if (options.SkeletalImport.Decode.InfluencePolicy == NorvesLib::Core::Skeletal::SkeletalInfluencePolicy::ReduceToFour)
            {
                const auto& report = skeletalResult.DecodeReport;
                std::cerr << std::setprecision(std::numeric_limits<double>::max_digits10)
                    << "skin_influences=reduce processed_vertices=" << report.ProcessedVertexCount
                    << " reduced_vertices=" << report.ReducedVertexCount
                    << " merged_joint_vertices=" << report.MergedJointVertexCount
                    << " renormalized_vertices=" << report.RenormalizedVertexCount
                    << " warning_vertices=" << report.WarningVertexCount
                    << " max_dropped_weight=" << report.MaximumDroppedWeight
                    << " mean_dropped_weight=" << report.MeanDroppedWeight << "\n";
                if (report.WarningVertexCount != 0)
                {
                    std::cerr << "\xe8\xad\xa6\xe5\x91\x8a\x3a\x20\xe8\x84\xb1\xe8\x90\xbd\x77\x65\x69\x67\x68\x74\xe3\x81\x8c\xe6\x8c\x87\xe5\xae\x9a\xe3\x81\xae\xe8\xad\xa6\xe5\x91\x8a\xe9\x96\xbe\xe5\x80\xa4\xe3\x82\x92\xe8\xb6\x85\xe3\x81\x88\xe3\x81\x9f\xe9\xa0\x82\xe7\x82\xb9\xe3\x81\x8c\xe3\x81\x82\xe3\x82\x8a\xe3\x81\xbe\xe3\x81\x99\x0a";
                }
            }
            if (options.SkeletalImport.Decode.CubicSplinePolicy == NorvesLib::Core::Skeletal::SkeletalCubicSplinePolicy::Bake)
            {
                const auto& report = skeletalResult.DecodeReport;
                std::cerr << std::setprecision(std::numeric_limits<double>::max_digits10)
                    << "cubicspline=bake baked_channels=" << report.BakedCubicChannelCount
                    << " input_keys=" << report.CubicInputKeyCount << " output_keys=" << report.CubicOutputKeyCount;
                if (report.BakedCubicTranslationChannelCount != 0)
                {
                    std::cerr << " max_translation_error_m=" << report.MaximumCubicTranslationErrorMeters;
                }
                if (report.BakedCubicRotationChannelCount != 0)
                {
                    std::cerr << " max_rotation_error_rad=" << report.MaximumCubicRotationErrorRadians;
                }
                if (report.BakedCubicScaleChannelCount != 0)
                {
                    std::cerr << " max_scale_error=" << report.MaximumCubicScaleError;
                }
                std::cerr << "\n";
                if (report.BakedCubicChannelCount != 0)
                {
                    std::cerr << "\xe8\xad\xa6\xe5\x91\x8a\x3a\x20\x43\x55\x42\x49\x43\x53\x50\x4c\x49\x4e\x45\xe3\x82\x92\xe8\xa8\xb1\xe5\xae\xb9\xe8\xaa\xa4\xe5\xb7\xae\xe5\x86\x85\xe3\x81\xae\x4c\x49\x4e\x45\x41\x52\xe5\x88\x97\xe3\x81\xb8\xe5\xa4\x89\xe6\x8f\x9b\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\x0a";
                }
            }
            if (options.SkeletalImport.Decode.MorphPolicy == NorvesLib::Core::Skeletal::SkeletalMorphPolicy::Drop)
            {
                const auto& report = skeletalResult.DecodeReport;
                std::cerr << "morph=drop dropped_targets=" << report.DroppedMorphTargetCount
                    << " mesh_target_width=" << report.MorphTargetWidth
                    << " mesh_weight_values=" << report.DroppedMorphMeshWeightCount
                    << " node_weight_values=" << report.DroppedMorphNodeWeightCount
                    << " animation_channels=" << report.DroppedMorphAnimationChannelCount << "\n";
                if (report.DroppedMorphTargetCount != 0 || report.DroppedMorphMeshWeightCount != 0 ||
                    report.DroppedMorphNodeWeightCount != 0 || report.DroppedMorphAnimationChannelCount != 0)
                {
                    std::cerr << "\xe8\xad\xa6\xe5\x91\x8a\x3a\x20\x6d\x6f\x72\x70\x68\xe3\x82\x92\xe9\x99\xa4\xe5\x8e\xbb\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82\xe5\x85\x83\xe3\x83\xa1\xe3\x83\x83\xe3\x82\xb7\xe3\x83\xa5\xe3\x81\xb8\xe3\x81\xae\xe7\x84\xbc\xe4\xbb\x98\xe3\x81\x91\xe3\x81\xaf\xe8\xa1\x8c\xe3\x81\xa3\xe3\x81\xa6\xe3\x81\x84\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93\x0a";
                }
            }
        }

        bool CookSkeletalModelAsset(const CookOptions& options, std::string& error,
                                    SkeletalCookDiagnostics* outSkeletal)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }
            NorvesLib::Core::Container::VariableArray<uint8_t> inputBytes;
            if (!ReadSkeletalBinaryFile(inputPath, inputBytes, error) ||
                !VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error))
            {
                return false;
            }
            CookedAssetPayload payload;
            const auto& reference = payload.Reference;
            if (!GuardClipReport(options, inputPath, packagePath, manifestPath, error) ||
                !PrepareSkeletalReference(options, payload.Reference, error))
            {
                return false;
            }
            const auto& logicalPath = reference.LogicalPath;
            const auto& entryName = reference.EntryName;
            const auto& variant = reference.Variant;
            const auto& format = reference.Format;
            const auto entryType = reference.EntryType;

            ModelCookFingerprint fingerprint;
            bool bSkipped=false;
            if (!TrySkipModelCook(options,inputPath,packagePath,manifestPath,{inputBytes.data(),inputBytes.size()},
                logicalPath,entryName,fingerprint,bSkipped,error))
            {
                return false;
            }
            if (bSkipped)
            {
                return UpdateReusedProvenance(options, manifestPath, logicalPath, fingerprint, nullptr, error);
            }

            ModelOutputPaths outputs{manifestPath, {packagePath}};
            SkeletalCookResult skeletalResult;
            SkeletalCookDiagnostics diagnostics;
            if (!NormalizeAndGuardModelOutputs(inputPath, inputBytes, outputs, error) ||
                !CookSkeletalModelPayload(options, inputPath, inputBytes, skeletalResult, diagnostics, error))
            {
                return false;
            }

            if (skeletalResult.bHasImportSettings)
            {
                const auto& sidecar = skeletalResult.ImportSettingsPath;
                if (!GuardImportSettingsOutput(packagePath, sidecar, error) ||
                    !GuardImportSettingsOutput(manifestPath, sidecar, error))
                {
                    return false;
                }
            }
            std::cout << "sidecar: " << (skeletalResult.bHasImportSettings ? DescribeCookPath(skeletalResult.ImportSettingsPath) : "none")
                      << " settings_hash=" << ToStdString(FormatAssetHashHex(skeletalResult.ImportSettingsHash)) << "\n";

            if (!FinishSkeletalPayload(skeletalResult, payload, error))
            {
                return false;
            }

            const std::filesystem::path manifestParent = manifestPath.parent_path();
            NorvesLib::Core::Container::AnsiString cookedPackagePath;
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestParent, cookedPackagePath, error))
            {
                return false;
            }

            uint64_t cookedHash = 0;
            NorvesLib::Core::Container::VariableArray<uint8_t> packageBytes;
            if (!BuildSingleSkeletalEntryPackage(entryName,
                                                 entryType,
                                                 payload.Bytes,
                                                 packageBytes,
                                                 cookedHash,
                                                 error))
            {
                return false;
            }

            const SkeletalManifestMetadata metadata{
                .VertexCount = reference.SkeletalMetadata.VertexCount,
                .IndexCount = reference.SkeletalMetadata.IndexCount,
                .JointCount = reference.SkeletalMetadata.JointCount,
                .ClipCount = reference.SkeletalMetadata.ClipCount,
                .SubmeshCount = reference.SkeletalMetadata.SubmeshCount,
                .MaterialSlotCount = reference.SkeletalMetadata.MaterialSlotCount,
            };
            NorvesLib::Core::Container::AnsiString manifestJson;
            if (!BuildSkeletalManifestJson(logicalPath,
                                   reference.SourceHash,
                                   variant,
                                   format,
                                   cookedPackagePath,
                                   entryName,
                                   metadata,
                                   cookedHash,
                                   manifestJson,
                                   error,
                                   options.Provenance.bPresent ? &options.Provenance.Value : nullptr))
            {
                return false;
            }

            if (!WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }

            if (!ValidateCookedSkeletalPackageOutput(packagePath,
                                                     entryName,
                                                     entryType,
                                                     payload.Bytes,
                                                     error) ||
                !ValidateSkeletalManifestOutput(manifestPath, manifestJson, error) ||
                !ValidateSkeletalAssetSystemOutput(manifestPath,
                                                   manifestJson,
                                                   logicalPath,
                                                   variant,
                                                   payload.Bytes,
                                                   error))
            {
                return false;
            }

            ReportSkeletalWarnings(options, skeletalResult);
            std::cerr << "AssetCook wrote skeletal model package=\"" << packagePath.generic_string()
                      << "\" manifest=\"" << manifestPath.generic_string()
                      << "\" source_bytes=" << inputBytes.size()
                      << " nvskel_bytes=" << payload.Bytes.size()
                      << " vertices=" << skeletalResult.VertexCount
                      << " indices=" << skeletalResult.IndexCount
                      << " joints=" << skeletalResult.JointCount
                      << " clips=" << skeletalResult.ClipCount
                      << " submeshes=" << skeletalResult.SubmeshCount
                      << " material_slots=" << skeletalResult.MaterialSlotCount
                      << "\n";
            if (outSkeletal)
            {
                *outSkeletal = diagnostics;
            }
            return true;
        }

        bool CollectModelInputs(const std::filesystem::path& inputPath, Core::Container::Span<const uint8_t> source,
                                const auto& model, AssetPayloadCookResult& result, std::string& error)
        {
            // 外部ファイルの列挙は出力配列を初期化するため、入力本体とは別に受け取る。
            Core::Container::VariableArray<std::filesystem::path> external;
            Core::Container::AnsiString reason;
            if (!CollectGltfExternalFilePaths(source, inputPath, external, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }
            for (auto& path : external)
            {
                result.InputFiles.push_back(std::move(path));
            }
            return !model.bHasImportSettings ||
                   MakeAbsolutePath(model.ImportSettingsPath, result.InputFiles.emplace_back(), error);
        }

        bool CookModelPayloads(const CookOptions& options, const std::filesystem::path& inputPath,
                               AssetPayloadCookResult& result, std::string& error)
        {
            // 材質画像が入力の一部を参照するので、変換が終わるまで配列を保持する。
            Core::Container::VariableArray<uint8_t> source;
            if (!ReadSkeletalBinaryFile(inputPath, source, error))
            {
                error = "モデルの入力ファイルを読み込めません。 " + DescribeCookPath(inputPath);
                return false;
            }
            if (!VerifyInputBytes(options, inputPath, source, error))
            {
                return false;
            }
            auto& model = result.Payloads.front();
            if (IsSupportedSkeletalCookFormat(options.Format))
            {
                SkeletalCookResult skeletal;
                SkeletalCookDiagnostics diagnostics;
                if (!PrepareSkeletalReference(options, model.Reference, error) ||
                    !CookSkeletalModelPayload(options, inputPath, source, skeletal, diagnostics, error) ||
                    !FinishSkeletalPayload(skeletal, model, error) ||
                    !CollectModelInputs(inputPath, source, skeletal, result, error))
                {
                    return false;
                }
                ReportSkeletalWarnings(options, skeletal);
                return true;
            }

            MeshCookResult mesh;
            Core::Asset::AssetCookedReference collisionReference;
            if (!PrepareAssetReference(options, model.Reference, error) ||
                !CookMeshPayload(options, inputPath, source, model, mesh, collisionReference, error))
            {
                return false;
            }
            WarnModelMaterials(model.Reference.LogicalPath, mesh);
            for (auto& path : mesh.InputFiles)
            {
                result.InputFiles.push_back(std::move(path));
            }
            if ((options.Generate.empty() && !CollectModelInputs(inputPath, source, mesh, result, error)) ||
                !PrepareModelPayloads(mesh, collisionReference, result.Payloads, error))
            {
                return false;
            }
            for (const auto& payload : result.Payloads)
            {
                const auto blob = AssetBlob::CopyBytes(payload.Bytes);
                if (!blob.IsValid() || !ValidateModelAssetPayload(payload.Reference.Kind, blob))
                {
                    error = "変換したモデル、画像、または衝突形状の内容が不正です。";
                    return false;
                }
            }
            return true;
        }

        // 骨格用の分岐は共通のオプション検査を通らないため、要求を受け取った時点でも確認する。
        bool ValidateReferenceManifestKind(const auto& options, auto& error)
        {
            if (!options.ReferenceManifestPaths.empty() && options.Kind != "material")
            {
                error = Utf8Text(u8"--reference-manifest は --kind material の場合だけ指定できます");
                return false;
            }
            return true;
        }

        bool SameMaterialFile(const std::filesystem::path& left, const std::filesystem::path& right,
                              std::error_code& ec)
        {
            const auto canonicalLeft = std::filesystem::weakly_canonical(left, ec);
            if (ec)
            {
                return false;
            }
            const auto canonicalRight = std::filesystem::weakly_canonical(right, ec);
            if (ec)
            {
                return false;
            }
            if (SameCookOutputPath(canonicalLeft, canonicalRight))
            {
                return true;
            }
            // 新規出力はパスだけで判定し、両方が存在するときはハードリンクも調べる。
            return std::filesystem::exists(left, ec) && std::filesystem::exists(right, ec) &&
                   std::filesystem::equivalent(left, right, ec);
        }

        bool GuardMaterialOutput(const std::filesystem::path& output, const std::filesystem::path& other,
                                 const char* description, auto& error)
        {
            std::error_code ec;
            const bool same = SameMaterialFile(output, other, ec);
            if (!ec && !same)
            {
                return true;
            }
            error = "--out ";
            error += DescribeCookPath(output);
            error += ec ? " と" : " は";
            error += description;
            error += "（";
            error += DescribeCookPath(other);
            error += ec ? "）のパスを確認できません。" : "）と同じファイルです。";
            return false;
        }

        bool GuardMaterialPackages(const std::filesystem::path& output, const std::filesystem::path& manifestPath,
                                   const AssetSystem& assets, const Core::Asset::AssetCookedReference* replacement,
                                   auto& error)
        {
            const auto parent = manifestPath.parent_path();
            for (size_t index = 0; index < assets.GetAssetCount(); ++index)
            {
                const auto& asset = assets.GetAssetReference(index);
                if (replacement && HasSameManifestKey(asset, *replacement))
                {
                    continue;
                }
                const auto package = parent / std::filesystem::path(asset.CookedPackage.begin(), asset.CookedPackage.end());
                const auto description = "資産「" + asset.LogicalPath + "」のパッケージ";
                if (!GuardMaterialOutput(output, package, description.c_str(), error))
                {
                    return false;
                }
            }
            return true;
        }

        struct TextureManifest
        {
            Core::Container::AnsiString Path;
            AssetSystem Assets;
        };

        bool LoadTextureManifests(const CookOptions& options, const std::filesystem::path& manifestPath,
                                  const std::filesystem::path& packagePath,
                                  Core::Container::VariableArray<TextureManifest>& manifests, auto& error)
        {
            using Core::Container::AnsiString;
            const auto load = [&](const std::filesystem::path& path)
            {
                std::filesystem::path absolute;
                AnsiString name, root;
                if (!MakeAbsolutePath(path, absolute, error) || !EncodeCookPathUtf8(absolute, name) ||
                    !EncodeCookPathUtf8(absolute.parent_path(), root))
                {
                    error = Utf8Text(u8"参照先の manifest のパスが不正です。");
                    error += DescribeCookPath(path);
                    return false;
                }
                if (!GuardMaterialOutput(packagePath, absolute, "参照目録 --reference-manifest", error))
                {
                    return false;
                }
                Core::Container::VariableArray<uint8_t> bytes;
                if (!ReadSkeletalBinaryFile(absolute, bytes, error) || bytes.empty())
                {
                    error = Utf8Text(u8"参照先の manifest を読み込めないか、ファイルが空です。");
                    error += name.c_str();
                    return false;
                }
                Core::Asset::AssetManifest parsed;
                if (!parsed.LoadFromJsonUtf8({bytes.data(), bytes.size()}, name))
                {
                    error = Utf8Text(u8"参照先の manifest を解析できません。");
                    error += name.c_str();
                    error += ": ";
                    error += parsed.GetParseError().c_str();
                    return false;
                }
                auto& manifest = manifests.emplace_back(name, AssetSystem(root));
                manifest.Assets.SetManifest(parsed);
                // 出力目録と同じファイルなら、統合後に残る行だけを検査する。
                std::error_code ec;
                const bool sameManifest = SameMaterialFile(manifestPath, absolute, ec);
                if (ec)
                {
                    error = "--out ";
                    error += DescribeCookPath(packagePath);
                    error += " の検査中に出力目録と参照目録を照合できません。";
                    error += name.c_str();
                    return false;
                }
                return sameManifest || GuardMaterialPackages(packagePath, absolute, manifest.Assets, nullptr, error);
            };

            if (options.ReferenceManifestPaths.empty())
            {
                std::error_code ec;
                const bool exists = std::filesystem::exists(manifestPath, ec);
                if (ec)
                {
                    error = Utf8Text(u8"参照先の manifest が存在するか確認できません。");
                    error += DescribeCookPath(manifestPath);
                    return false;
                }
                return !exists || load(manifestPath);
            }

            // 後ろの manifest が壊れていても見逃さないよう、検索前にすべて読み込む。
            manifests.reserve(options.ReferenceManifestPaths.size());
            for (const auto& path : options.ReferenceManifestPaths)
            {
                if (!load(path))
                {
                    return false;
                }
            }
            return true;
        }

        bool CookMaterialTexture(const MaterialTextureInput& input, FurMaterialTextureSource& source,
                                 Core::Container::AnsiString& reason, auto& error)
        {
            Core::Container::AnsiString sourceName;
            Core::Container::VariableArray<uint8_t> bytes;
            if (!EncodeCookPathUtf8(input.SourcePath, sourceName) ||
                !ReadSkeletalBinaryFile(input.SourcePath, bytes, error))
            {
                reason = "材質が参照する元画像を読み込めません。" + sourceName;
                return false;
            }

            // asset-set のテクスチャ行は用途・品質を指定しない。パッケージに入る NVTEX 全体をハッシュする。
            TextureCookResult texture;
            source.Format = input.Format;
            if (!CookTextureToNvtex(bytes.data(), bytes.size(), input.Format.c_str(), sourceName, texture, reason))
            {
                return false;
            }
            source.NvtexBytes = std::move(texture.NvtexBytes);
            source.CookedHash = ComputeAssetPackagePayloadHash(source.NvtexBytes.data(), source.NvtexBytes.size());
            return true;
        }

        bool CookFurMaterialAsset(const CookOptions& options, auto& error)
        {
            using Core::Container::AnsiString;
            using Core::Container::VariableArray;
            namespace Format = Core::Asset::CookedFurMaterialFormatV0;

            std::filesystem::path inputPath, packagePath, manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }
            if (!GuardMaterialOutput(packagePath, inputPath, "材質の入力 JSON", error) ||
                !GuardMaterialOutput(packagePath, manifestPath, "出力目録 --manifest", error))
            {
                return false;
            }
            Core::Asset::AssetCookedReference reference;
            reference.Kind = AssetKind::Material;
            reference.Variant = options.Variant.c_str();
            reference.Format = Format::ManifestFormat;
            reference.EntryType = Format::PackageEntryType;
            reference.EntryTypeText = "Mat0";
            reference.CookedVersion = 0;
            if (!NormalizeSkeletalManifestPath(AnsiString(options.LogicalPath.c_str()), reference.LogicalPath, error) ||
                !NormalizeSkeletalManifestPath(AnsiString(options.EntryName.c_str()), reference.EntryName, error) ||
                !ValidateSkeletalAsciiField(reference.Variant, error))
            {
                return false;
            }

            VariableArray<uint8_t> inputBytes;
            if (!ReadSkeletalBinaryFile(inputPath, inputBytes, error))
            {
                error = Utf8Text(u8"材質の JSON を読み込めません。");
                error += DescribeCookPath(inputPath);
                return false;
            }
            if (!VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error))
            {
                return false;
            }
            VariableArray<TextureManifest> manifests;
            if (options.MaterialTextures.empty() &&
                !LoadTextureManifests(options, manifestPath, packagePath, manifests, error))
            {
                return false;
            }
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(),
                                                         reference.CookedPackage, error))
            {
                return false;
            }
            const FurMaterialTextureResolver resolve = [&](const AnsiString& path, FurMaterialTextureSource& source,
                                                           AnsiString& reason)
            {
                if (!options.MaterialTextures.empty())
                {
                    for (const auto& input : options.MaterialTextures)
                    {
                        if (input.LogicalPath == path)
                        {
                            return CookMaterialTexture(input, source, reason, error);
                        }
                    }
                    reason = "材質の参照先が asset-set の入力にありません。";
                    return false;
                }
                for (const auto& manifest : manifests)
                {
                    // 未登録のときに ResolveAsset が元画像を読み込むのを避ける。
                    if (!manifest.Assets.FindCookedVariant(path, AssetKind::Texture, reference.Variant).ShouldUseCooked())
                    {
                        continue;
                    }
                    const auto result = manifest.Assets.ResolveAsset(path, AssetKind::Texture, reference.Variant);
                    if (result.Status != AssetResolveStatus::SuccessCooked || !result.UsedCooked())
                    {
                        reason = "参照先のパッケージを読み込めないか、内容が manifest と一致しません。manifest=" +
                                 manifest.Path + " package=" + result.CookedReference.CookedPackage +
                                 " format=" + result.CookedReference.Format;
                        return false;
                    }
                    source.Format = result.CookedReference.Format;
                    source.CookedHash = result.CookedReference.CookedHash;
                    const auto bytes = result.Blob.GetSpan();
                    source.NvtexBytes.assign(bytes.begin(), bytes.end());
                    return true;
                }
                reason = "cook 済みのテクスチャが見つかりません。variant=" + reference.Variant;
                if (manifests.empty())
                {
                    reason += "。--reference-manifest が未指定で、出力先の manifest もありません。";
                    reason += DescribeCookPath(manifestPath).c_str();
                }
                for (const auto& manifest : manifests)
                {
                    reason += " manifest=";
                    reason += manifest.Path;
                }
                return false;
            };

            FurMaterialCookResult result;
            AnsiString cookError;
            if (!CookFurMaterialToNvmat(inputBytes, resolve, result, cookError))
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            VariableArray<uint8_t> packageBytes;
            if (!BuildSingleSkeletalEntryPackage(reference.EntryName, reference.EntryType, result.NvmatBytes,
                                                  packageBytes, reference.CookedHash, error))
            {
                return false;
            }
            reference.SourceHash = result.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.CookedHashHex = FormatAssetHashHex(reference.CookedHash);
            AnsiString manifestJson;
            ApplyCookProvenance(options.Provenance, reference);
            if (!BuildMergedManifestJson(manifestPath, {&reference, 1}, manifestJson, error))
            {
                return false;
            }
            AssetSystem merged;
            AnsiString manifestName;
            if (!EncodeCookPathUtf8(manifestPath, manifestName) ||
                !merged.LoadManifestFromJsonText(ToCoreString(manifestJson), manifestName))
            {
                error = "統合後の目録を確認できません。--out ";
                error += DescribeCookPath(packagePath);
                return false;
            }
            if (!GuardMaterialPackages(packagePath, manifestPath, merged, &reference, error) ||
                !WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error) ||
                !ValidateSkeletalManifestOutput(manifestPath, manifestJson, error))
            {
                return false;
            }
            if (!ValidateFurMaterialAssetSystemOutput(manifestPath, manifestJson, reference.LogicalPath,
                                                       reference.Variant, result.NvmatBytes, cookError))
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            std::cerr << Utf8Text(u8"材質を書き出しました。package=\"") << DescribeCookPath(packagePath)
                      << "\" manifest=\"" << DescribeCookPath(manifestPath)
                      << "\" nvmat_bytes=" << result.NvmatBytes.size()
                      << " cooked_hash=" << reference.CookedHashHex.c_str() << "\n";
            return true;
        }

        const char* AudioCategoryName(Core::Asset::CookedAudioCategory category)
        {
            using enum Core::Asset::CookedAudioCategory;
            switch (category)
            {
            case Sfx: return "sfx";
            case Ambience: return "ambience";
            case Footstep: return "footstep";
            case Music: return "music";
            case Ui: return "ui";
            case Unspecified: return "";
            }
            return "";
        }

        void LogAudioCook(const Core::Container::AnsiString& logicalPath, const AudioCookResult& result,
                          const Core::AssetImport::LoadedAudioImportSettings& loaded, size_t sourceSize, size_t cookedSize,
                          const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath)
        {
            using Core::Container::AnsiString;
            AnsiString log;
            const auto text = [&](const char* prefix, const AnsiString& value)
            {
                log += prefix;
                if (value.empty())
                {
                    log += "none";
                    return;
                }
                Core::JsonWriter writer;
                writer.WriteStringElement(value);
                log += writer.ToString();
            };
            const auto number = [&](const char* prefix, auto value, bool available = true)
            {
                log += prefix;
                if (!available)
                {
                    log += "none";
                    return;
                }
                char buffer[64];
                const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
                if (converted.ec == std::errc{})
                {
                    log.append(buffer, static_cast<size_t>(converted.ptr - buffer));
                }
                else
                {
                    log += "none";
                }
            };
            const auto loop = [&]()
            {
                number(" loop=[", result.LoopStartFrame);
                number(",", result.LoopEndFrame);
                log += ')';
            };

            // 並列で処理する別の音声のログが行の途中に入らないよう、2 行をまとめて書く。
            text("AssetCook wrote audio package=", DescribeCookPath(packagePath).c_str());
            text(" manifest=", DescribeCookPath(manifestPath).c_str());
            number(" source_bytes=", sourceSize);
            number(" nvaud_bytes=", cookedSize);
            number(" sample_rate=", result.SampleRate);
            number(" channels=", result.ChannelCount);
            number(" frames=", result.FrameCount);
            if (result.bHasLoop)
            {
                loop();
            }
            log += '\n';

            const auto& measured = result.Measurement;
            text("AUDIO_COOK path=", logicalPath);
            number(" duration_s=", measured.DurationSeconds);
            number(" peak_dbfs=", measured.PeakDbfs, measured.bHasPeak);
            number(" lufs=", measured.IntegratedLufs, measured.bHasLoudness);
            const bool bPcm16 = result.Codec == Core::Asset::CookedAudioCodec::Pcm16;
            number(" clipped_samples=", result.ClippedSamples, bPcm16);
            number(" trimmed_frames=", result.TrimmedFrames, bPcm16);
            number(" seam_diff_rms=", measured.SeamDifferenceRms, measured.bHasSeam);
            number(" normalize_gain_db=", result.NormalizeGainDb, result.bNormalized);
            number(" gain_db=", result.GainDb, result.CookedVersion == Core::Asset::CookedAudioFormatV1::VersionMajor);
            text(" category=", AudioCategoryName(result.Category));
            if (result.bHasLoop)
            {
                loop();
            }
            else
            {
                log += " loop=none";
            }
            text(" sidecar=", loaded.bPresent ? DescribeCookPath(loaded.Path).c_str() : "");
            text(" meta_source=", loaded.Settings.MetaSource);
            text(" meta_conversion=", loaded.Settings.MetaConversion);
            log += '\n';
            std::cerr.write(log.data(), static_cast<std::streamsize>(log.size()));
        }

        bool LoadAudioSettings(const CookOptions& options, const std::filesystem::path& inputPath,
                               Core::AssetImport::LoadedAudioImportSettings& loaded, std::string& error)
        {
            const auto outcome = Core::AssetImport::LoadAudioImportSettings(inputPath, options.ImportSettings, loaded);
            if (outcome.Result != Core::AssetImport::SettingsFileResult::Success)
            {
                auto sidecar = options.ImportSettings.OverridePath;
                if (sidecar.empty())
                {
                    sidecar = inputPath;
                    sidecar += ".import.json";
                }
                error = "音声の設定ファイル（sidecar）を使えません: " + ToStdString(Core::AssetImport::DescribeSettingsFileOutcome(outcome)) +
                        " (" + DescribeCookPath(sidecar) + ")";
                return false;
            }
            return true;
        }

        struct AudioPayloadInfo
        {
            AudioCookResult Result;
            size_t SourceBytes = 0;
        };

        bool CookAudioPayload(const CookOptions& options, const std::filesystem::path& inputPath,
                              const Core::AssetImport::LoadedAudioImportSettings& loaded,
                              CookedAssetPayload& payload, AudioPayloadInfo& info, std::string& error)
        {
            NorvesLib::Core::Container::VariableArray<uint8_t> inputBytes;
            if (!ReadSkeletalBinaryFile(inputPath, inputBytes, error) ||
                !VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error))
            {
                return false;
            }

            const NorvesLib::Core::Container::AnsiString sourceLogicalPath(options.LogicalPath.c_str());
            const NorvesLib::Core::Container::AnsiString sourceEntryName(options.EntryName.c_str());
            const NorvesLib::Core::Container::AnsiString variant(options.Variant.c_str());
            const NorvesLib::Core::Container::AnsiString format(options.Format.c_str());
            NorvesLib::Core::Container::AnsiString logicalPath;
            NorvesLib::Core::Container::AnsiString entryName;
            if (!NormalizeSkeletalManifestPath(sourceLogicalPath, logicalPath, error) ||
                !NormalizeSkeletalManifestPath(sourceEntryName, entryName, error) ||
                !ValidateSkeletalAsciiField(variant, error) ||
                !ValidateSkeletalAsciiField(format, error))
            {
                return false;
            }

            info.SourceBytes = inputBytes.size();
            auto& audioResult = info.Result;
            NorvesLib::Core::Container::AnsiString audioError;
            const bool bCooked = format == Core::Asset::CookedAudioFormatV1::ManifestFormatVorbis
                ? CookOggToNvaudV1(inputBytes.data(), inputBytes.size(), loaded.Settings, audioResult, audioError)
                : CookWaveToNvaud(inputBytes.data(), inputBytes.size(), format, loaded.Settings, audioResult, audioError);
            if (!bCooked)
            {
                error.assign(audioError.data(), audioError.size());
                return false;
            }

            auto& reference = payload.Reference;
            reference.LogicalPath = logicalPath;
            reference.Kind = AssetKind::Audio;
            reference.SourceHash = audioResult.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.Variant = variant;
            reference.Format = format;
            reference.EntryName = entryName;
            reference.EntryType = audioResult.EntryType;
            reference.EntryTypeText = audioResult.EntryTypeText;
            reference.CookedVersion = audioResult.CookedVersion;

            payload.Bytes = std::move(audioResult.NvaudBytes);
            for (const auto& warning : audioResult.Warnings)
            {
                std::cerr << "警告: " << warning.c_str() << "\n";
            }
            return true;
        }

        bool CookAudioAsset(const CookOptions& options, std::string& error, AudioCookDiagnostics* outAudio)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }

            Core::AssetImport::LoadedAudioImportSettings loaded;
            if (!LoadAudioSettings(options, inputPath, loaded, error) ||
                (loaded.bPresent && (!GuardImportSettingsOutput(packagePath, loaded.Path, error) ||
                                     !GuardImportSettingsOutput(manifestPath, loaded.Path, error))))
            {
                return false;
            }

            CookedAssetPayload payload;
            AudioPayloadInfo info;
            if (!CookAudioPayload(options, inputPath, loaded, payload, info, error))
            {
                return false;
            }
            auto& reference = payload.Reference;
            const auto& audioResult = info.Result;

            const std::filesystem::path manifestParent = manifestPath.parent_path();
            NorvesLib::Core::Container::AnsiString cookedPackagePath;
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestParent, cookedPackagePath, error))
            {
                return false;
            }

            uint64_t cookedHash = 0;
            NorvesLib::Core::Container::VariableArray<uint8_t> packageBytes;
            if (!BuildSingleSkeletalEntryPackage(
                    reference.EntryName,
                    reference.EntryType,
                    payload.Bytes,
                    packageBytes,
                    cookedHash,
                    error))
            {
                return false;
            }

            reference.CookedPackage = cookedPackagePath;
            reference.CookedHash = cookedHash;
            reference.CookedHashHex = FormatAssetHashHex(cookedHash);

            NorvesLib::Core::Container::AnsiString manifestJson;
            ApplyCookProvenance(options.Provenance, reference);
            if (!BuildMergedManifestJson(manifestPath, {&reference, 1}, manifestJson, error))
            {
                return false;
            }
            if (!WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }
            if (!ValidateSkeletalManifestOutput(manifestPath, manifestJson, error) ||
                !ValidateAudioAssetSystemOutput(
                    manifestPath, manifestJson, reference.LogicalPath, reference.Variant, payload.Bytes, error))
            {
                return false;
            }

            if (outAudio)
            {
                outAudio->bAvailable = audioResult.Codec == Core::Asset::CookedAudioCodec::Pcm16;
                outAudio->ClippedSamples = audioResult.ClippedSamples;
                outAudio->TrimmedFrames = audioResult.TrimmedFrames;
            }
            LogAudioCook(reference.LogicalPath, audioResult, loaded, info.SourceBytes, payload.Bytes.size(),
                         packagePath, manifestPath);
            return true;
        }

        bool CookEnvironmentAsset(const CookOptions& options, const std::filesystem::path& packagePath,
                                  const std::filesystem::path& manifestPath, std::string& error)
        {
            using namespace Core::Asset::CookedEnvironmentFormatV0;
            using Core::Container::AnsiString;
            using Core::Rendering::IblDerivedDataVersion;

            std::filesystem::path inputPath;
            AnsiString sourceName;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) || !EncodeCookPathUtf8(inputPath, sourceName))
            {
                error = "環境マップの入力パスを取得できませんでした。";
                return false;
            }
            Core::Container::VariableArray<std::filesystem::path> inputs{inputPath};
            if (!options.Provenance.FilePath.empty())
            {
                inputs.push_back(options.Provenance.FilePath);
            }
            if (!GuardGeneratedOutputs(packagePath, manifestPath, AssetKind::Environment, std::move(inputs), error))
            {
                return false;
            }

            AnsiString logicalPath, entryName, cookedPackage;
            const AnsiString variant(options.Variant.empty() ? Core::Asset::AssetManifest::DefaultVariant
                                                             : options.Variant.c_str());
            if (!NormalizeSkeletalManifestPath(options.LogicalPath, logicalPath, error) ||
                !NormalizeSkeletalManifestPath(options.EntryName, entryName, error) ||
                !ValidateSkeletalAsciiField(variant, error))
            {
                error = "環境マップの論理パス、エントリ名、バリアントには有効な ASCII 文字列を指定してください。";
                return false;
            }
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(), cookedPackage, error))
            {
                return false;
            }

            ByteArray bytes;
            if (!ReadSkeletalBinaryFile(inputPath, bytes, error))
            {
                error = "環境マップの入力ファイルを読み込めませんでした。";
                return false;
            }
            if (!VerifyInputBytes(options, inputPath, bytes, error))
            {
                return false;
            }
            const uint64_t sourceHash = ComputeAssetPackagePayloadHash(bytes.data(), bytes.size());
            const float scale = options.bHasLuminanceScaleNits ? options.LuminanceScaleNits
                : Core::Rendering::LightingPassSettings{}.EnvironmentLuminanceScaleNits;
            EnvironmentCookResult cooked;
            AnsiString reason;
            if (!CookEnvironment(std::move(bytes), sourceName, scale, ResolveBlockQuality(options.Quality), cooked, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }

            struct EnvironmentEntry
            {
                const char* Suffix;
                const ByteArray& Bytes;
            };
            const EnvironmentEntry textures[] =
            {
                {"", cooked.Radiance.NvtexBytes},
                {DiffuseSuffix, cooked.Diffuse.NvtexBytes},
                {PrefilterSuffix, cooked.Prefilter.NvtexBytes}
            };
            Core::Asset::AssetCookedReference references[std::size(textures)];
            PackWriterEntry entries[std::size(textures)];
            for (size_t index = 0; index < std::size(entries); ++index)
            {
                auto& reference = references[index];
                reference.Kind = AssetKind::Environment;
                reference.LogicalPath = logicalPath + textures[index].Suffix;
                reference.EntryName = entryName + textures[index].Suffix;
                reference.Variant = variant;
                reference.Format = ManifestFormat;
                reference.CookedPackage = cookedPackage;
                reference.EntryType = PackageEntryType;
                reference.EntryTypeText = EntryTypeText;
                reference.SourceHash = sourceHash;
                reference.SourceHashHex = FormatAssetHashHex(sourceHash);
                reference.CookedVersion = 0;
                reference.bHasEnvironmentMetadata = true;
                reference.EnvironmentMetadata = {scale, IblDerivedDataVersion};
                ApplyCookProvenance(options.Provenance, reference);
                entries[index] = {reference.EntryName, PackageEntryType, textures[index].Bytes, PackCompression::None};
            }

            PackLayout layout;
            if (!BuildPackLayout(entries, MinimumAlignment, layout, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }
            for (size_t index = 0; index < std::size(references); ++index)
            {
                references[index].CookedHash = layout.PayloadHashes[index];
                references[index].CookedHashHex = FormatAssetHashHex(layout.PayloadHashes[index]);
            }
            AnsiString manifestJson;
            if (!BuildMergedManifestJson(manifestPath, references, manifestJson, error))
            {
                return false;
            }
            ByteArray packageBytes;
            if (layout.PackageSize > packageBytes.max_size())
            {
                error = "環境マップのパッケージが出力バッファの上限を超えています。";
                return false;
            }
            packageBytes.resize(static_cast<size_t>(layout.PackageSize));
            if (!WritePackBytes(entries, layout, packageBytes, reason))
            {
                error.assign(reason.data(), reason.size());
                return false;
            }
            if (!WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                error = "環境マップのパッケージまたはマニフェストを書き出せませんでした。";
                return false;
            }
            ByteArray{}.swap(packageBytes);
            if (!ValidateEnvironmentAssetSystemOutput(manifestPath, references[0], cooked, error))
            {
                return false;
            }

            char scaleText[64] = {};
            std::to_chars(scaleText, scaleText + sizeof(scaleText) - 1, scale);
            std::cout << "ENVIRONMENT_COOKED size=" << cooked.Width << "x" << cooked.Height
                      << " luminance_scale_nits=" << scaleText
                      << " ibl_version=" << IblDerivedDataVersion
                      << " radiance_bytes=" << cooked.Radiance.NvtexBytes.size()
                      << " diffuse_bytes=" << cooked.Diffuse.NvtexBytes.size()
                      << " prefilter_bytes=" << cooked.Prefilter.NvtexBytes.size() << "\n";
            return true;
        }

        bool CookVideoAsset(const SingleAssetCookRequest& request, CookOptions& options, std::string& error)
        {
            using Core::Container::AnsiString;
            using Core::Container::VariableArray;

            auto& inputPath = options.InputPath;
            auto& packagePath = options.PackagePath;
            auto& manifestPath = options.ManifestPath;
            if (!MakeAbsolutePath(inputPath, inputPath, error) ||
                !MakeAbsolutePath(packagePath, packagePath, error) ||
                !MakeAbsolutePath(manifestPath, manifestPath, error))
            {
                return false;
            }

            VariableArray<uint8_t> inputBytes;
            if (!ReadSkeletalBinaryFile(inputPath, inputBytes, error) ||
                !VerifyInputBytes(options, inputPath, {inputBytes.data(), inputBytes.size()}, error))
            {
                return false;
            }

            Core::Asset::AssetCookedReference reference;
            reference.Kind = AssetKind::Video;
            reference.Variant = options.Variant.c_str();
            reference.Format = options.Format.c_str();
            const auto manifestParent = manifestPath.parent_path();
            if (!NormalizeSkeletalManifestPath(options.LogicalPath, reference.LogicalPath, error) ||
                !NormalizeSkeletalManifestPath(options.EntryName, reference.EntryName, error) ||
                !ValidateSkeletalAsciiField(reference.Variant, error) ||
                !ValidateSkeletalAsciiField(reference.Format, error))
            {
                return false;
            }

            VideoCookResult video;
            AnsiString videoError;
            if (!CookIvfToNvvid(inputBytes.data(), inputBytes.size(), reference.Format, options.Video, video, videoError))
            {
                error.assign(videoError.data(), videoError.size());
                return false;
            }

            Core::Asset::AssetManifest manifest;
            VideoManifestMetadata videos;
            if (!LoadExistingManifest(manifestPath, manifest, error, &videos))
            {
                return false;
            }
            CookPreparedPlan plan;
            if (!PrepareCookOutputPlan(request, CookerRevisions::Video, &manifest, plan, videoError))
            {
                error = Utf8Text(u8"動画の出力先を確認できませんでした。--out と --manifest にはローカルドライブ上の"
                                 u8"異なるパスを ASCII 文字で指定してください。入力やほかのアセットの出力と重なるパスは使えません。 ");
                error.append(videoError.data(), videoError.size());
                return false;
            }
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestParent, reference.CookedPackage, error))
            {
                return false;
            }

            reference.SourceHash = video.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.EntryType = Core::Asset::CookedVideoFormatV0::EntryType;
            reference.EntryTypeText = "Vid0";
            reference.CookedVersion = 0;
            reference.bHasVideoMetadata = true;
            reference.VideoMetadata.FrameCount = video.FrameCount;
            reference.VideoMetadata.FpsNumerator = video.FpsNumerator;
            reference.VideoMetadata.FpsDenominator = video.FpsDenominator;

            reference.PreservedMetadataJson = BuildVideoMetadataJson(reference.VideoMetadata, video.FrameHashes);
            VariableArray<uint8_t> packageBytes;
            if (!BuildSingleSkeletalEntryPackage(reference.EntryName, reference.EntryType, video.NvvidBytes,
                                                 packageBytes, reference.CookedHash, error))
            {
                return false;
            }
            reference.CookedHashHex = FormatAssetHashHex(reference.CookedHash);

            AnsiString manifestRoot, manifestName, packageName;
            if (!EncodeCookPathUtf8(manifestParent, manifestRoot) || !EncodeCookPathUtf8(manifestPath, manifestName) ||
                !EncodeCookPathUtf8(packagePath, packageName))
            {
                error = Utf8Text(u8"動画の出力パスを UTF-8 に変換できませんでした。");
                return false;
            }
            AnsiString manifestJson;
            ApplyCookProvenance(options.Provenance, reference);
            if (!MergeValidatedManifestReferences(manifest, videos, {&reference, 1}, manifestJson, error) ||
                !WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error) ||
                !ValidateVideoAssetSystemOutput(manifestRoot, manifestPath, reference.LogicalPath,
                                                reference.Variant, video.NvvidBytes, video.FrameHashes, error))
            {
                return false;
            }

            if (!video.bFirstFrameKeyConfirmed)
            {
                std::cerr << Utf8Text(u8"警告: 先頭のフレームが AV1 のキーフレームであることを確認できませんでした。\n");
            }
            std::cerr << Utf8Text(u8"AssetCook が動画を書き出しました。 package=\"") << packageName.c_str()
                      << "\" manifest=\"" << manifestName.c_str()
                      << "\" source_bytes=" << inputBytes.size()
                      << " nvvid_bytes=" << video.NvvidBytes.size()
                      << " size=" << video.Width << "x" << video.Height
                      << " fps=" << video.FpsNumerator << "/" << video.FpsDenominator
                      << " frames=" << video.FrameCount
                      << " decoded_frames=" << video.FrameHashes.size()
                      << " keyframes=" << video.KeyframeCount << "\n";
            return true;
        }

        // 地形の警告はコンパイル時の実行文字コードなので、標準エラー用に UTF-8 へ揃える。
        std::string TerrainWarningUtf8(const NorvesLib::Core::Container::AnsiString& warning)
        {
#if defined(_WIN32)
#if defined(_MSVC_EXECUTION_CHARACTER_SET)
            constexpr UINT sourceCodePage = _MSVC_EXECUTION_CHARACTER_SET;
#else
            constexpr UINT sourceCodePage = CP_ACP;
#endif
            if (sourceCodePage != CP_UTF8 && !warning.empty() &&
                warning.size() <= static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                const int sourceSize = static_cast<int>(warning.size());
                const int wideSize = MultiByteToWideChar(sourceCodePage, 0, warning.data(), sourceSize, nullptr, 0);
                if (wideSize > 0)
                {
                    std::wstring wide(static_cast<size_t>(wideSize), L'\0');
                    if (MultiByteToWideChar(sourceCodePage, 0, warning.data(), sourceSize, wide.data(), wideSize) == wideSize)
                    {
                        const int utf8Size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideSize, nullptr, 0, nullptr, nullptr);
                        if (utf8Size > 0)
                        {
                            std::string utf8(static_cast<size_t>(utf8Size), '\0');
                            if (WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideSize, utf8.data(), utf8Size, nullptr, nullptr) == utf8Size)
                            {
                                return utf8;
                            }
                        }
                    }
                }
            }
#endif
            return ToStdString(warning);
        }

        bool CookGrassFieldAsset(const CookOptions& options, std::string& error)
        {
            std::filesystem::path inputPath, packagePath, manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }
            using NorvesLib::Core::Container::AnsiString;
            using NorvesLib::Core::Container::VariableArray;
            AnsiString logicalPath, entryName, cookedPackagePath;
            const AnsiString variant(options.Variant.empty() ? "default" : options.Variant.c_str());
            if (!NormalizeSkeletalManifestPath(AnsiString(options.LogicalPath.c_str()), logicalPath, error) ||
                !NormalizeSkeletalManifestPath(AnsiString(options.EntryName.c_str()), entryName, error) ||
                !ValidateSkeletalAsciiField(variant, error) ||
                !MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(), cookedPackagePath, error))
            {
                return false;
            }
            GrassFieldCookResult result;
            AnsiString cookError;
            CookProvenanceSourceGuard guard;
            if (!guard.Open(options.Provenance, inputPath, cookError) ||
                !CookGrassFieldSpecFile(inputPath, result, cookError))
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            guard.Close();
            uint64_t cookedHash = 0;
            VariableArray<uint8_t> packageBytes;
            constexpr auto EntryType = Core::Asset::CookedGrassFieldFormatV0::PackageEntryType;
            if (!BuildSingleSkeletalEntryPackage(entryName, EntryType, result.Bytes, packageBytes, cookedHash, error))
            {
                return false;
            }
            Core::Asset::AssetCookedReference reference;
            reference.LogicalPath = logicalPath;
            reference.Kind = AssetKind::World;
            reference.SourceHash = result.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.Variant = variant;
            reference.Format = Core::Asset::CookedGrassFieldFormatV0::ManifestFormat;
            reference.CookedPackage = cookedPackagePath;
            reference.EntryName = entryName;
            reference.EntryType = EntryType;
            reference.EntryTypeText = "Gfd0";
            reference.CookedHash = cookedHash;
            reference.CookedHashHex = FormatAssetHashHex(cookedHash);
            reference.CookedVersion = 0;
            AnsiString manifestJson;
            ApplyCookProvenance(options.Provenance, reference);
            if (!BuildMergedManifestJson(manifestPath, {&reference, 1}, manifestJson, error) ||
                !WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error) ||
                !ValidateSkeletalManifestOutput(manifestPath, manifestJson, error) ||
                !ValidatePackageOutput(packagePath, ToStdString(entryName), EntryType,
                    std::vector<uint8_t>(result.Bytes.begin(), result.Bytes.end()), error))
            {
                return false;
            }
            std::cout << "GRASS_FIELD_COOKED chunks=" << result.ChunkCount << " species=" << result.SpeciesCount
                      << " bytes=" << result.Bytes.size() << " payload_hash=" << FormatAssetHashHex(result.PayloadHash).c_str() << "\n";
            return true;
        }

        bool ValidateMeshSequencePackage(const std::filesystem::path& packagePath,
                                         const Core::Asset::AssetCookedReference& reference,
                                         Core::Container::VariableArray<uint8_t> expected, std::string& error)
        {
            FileStream::Package package;
            Core::Container::String path;
            if (!Core::Gltf::NativeSourcePathToUtf8(packagePath, path) || !package.Load(path))
            {
                error = "メッシュ列のパッケージを読み戻せません。";
                return false;
            }
            const auto blob = package.OpenEntry(reference.EntryName, reference.EntryType);
            if (!blob.IsValid() || blob.GetSize() != expected.size() ||
                std::memcmp(blob.GetData(), expected.data(), expected.size()) != 0)
            {
                error = "パッケージから読み戻したメッシュ列が書き出した内容と一致しません。";
                return false;
            }
            Core::Container::VariableArray<uint8_t>{}.swap(expected);
            const auto parsed = Core::Asset::ParseCookedMeshSequence(blob);
            if (!parsed.Succeeded())
            {
                error = "読み戻したメッシュ列の形式が不正です。";
                error += Core::Asset::GetCookedMeshSequenceParseStatusName(parsed.Status);
                return false;
            }
            return true;
        }

        bool CookMeshSequenceAsset(const CookOptions& options, const std::filesystem::path& packagePath,
                                   const std::filesystem::path& manifestPath, std::string& error)
        {
            namespace Format = Core::Asset::CookedMeshSequenceFormatV0;
            using Core::Container::AnsiString;
            Core::Asset::AssetCookedReference reference;
            reference.Variant = options.Variant.empty() ? "default" : options.Variant.c_str();
            std::filesystem::path inputPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !NormalizeSkeletalManifestPath(options.LogicalPath.c_str(), reference.LogicalPath, error) ||
                !NormalizeSkeletalManifestPath(options.EntryName.c_str(), reference.EntryName, error) ||
                !ValidateSkeletalAsciiField(reference.Variant, error) ||
                !MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(), reference.CookedPackage, error))
            {
                return false;
            }

            MeshSequenceCookResult result;
            AnsiString cookError;
            CookProvenanceSourceGuard guard;
            if (!guard.Open(options.Provenance, inputPath, cookError))
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            const bool bCooked = IsFluidLiquidGenerate(options.Generate)
                ? BakeFluidLiquidSpecFile(inputPath, options.FluidLiquidThreads, PrintFluidLiquidFrame, result, cookError)
                : CookMeshSequenceSpecFile(inputPath, options.ImportSettings, result, cookError);
            if (!bCooked)
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            guard.Close();
            for (const auto& warning : result.Warnings)
            {
                std::cerr << "警告: " << warning.c_str() << "\n";
            }
            if (!GuardGeneratedOutputs(packagePath, manifestPath, AssetKind::World, std::move(result.InputFiles), error))
            {
                return false;
            }

            reference.Kind = AssetKind::World;
            reference.Format = Format::ManifestFormat;
            reference.EntryType = Format::PackageEntryType;
            reference.EntryTypeText = FormatAssetPackageFourCCText(reference.EntryType);
            reference.CookedVersion = Format::Version;
            reference.SourceHash = result.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(result.SourceHash);
            AnsiString manifestJson;
            {
                // 無圧縮の本体を直接書き、パッケージ全体の複製を作らない。
                const PackWriterEntry entry{reference.EntryName, reference.EntryType, result.Bytes, PackCompression::None};
                PackLayout layout;
                if (!BuildPackLayout({&entry, 1}, MinimumAlignment, layout, cookError))
                {
                    error.assign(cookError.data(), cookError.size());
                    return false;
                }
                reference.CookedHash = layout.PayloadHashes[0];
                reference.CookedHashHex = FormatAssetHashHex(reference.CookedHash);
                ApplyCookProvenance(options.Provenance, reference);
                if (!BuildMergedManifestJson(manifestPath, {&reference, 1}, manifestJson, error))
                {
                    return false;
                }
                if (!WritePackFile(packagePath, {&entry, 1}, layout, cookError))
                {
                    error.assign(cookError.data(), cookError.size());
                    return false;
                }
            }

            const size_t byteCount = result.Bytes.size();
            if (!ValidateMeshSequencePackage(packagePath, reference, std::move(result.Bytes), error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error) ||
                !ValidateSkeletalManifestOutput(manifestPath, manifestJson, error))
            {
                return false;
            }
            if (result.bHasImportSettings)
            {
                std::cout << "sidecar: " << DescribeCookPath(result.ImportSettingsPath) << "\n";
            }
            std::cout << "MESH_SEQUENCE_COOKED frames=" << result.FrameCount << " empty=" << result.EmptyFrameCount
                      << " max_vertices=" << result.MaxVertexCount << " max_triangles=" << result.MaxTriangleCount
                      << " velocity=" << (result.bHasVelocity ? 1 : 0) << " scale=" << result.AppliedScale
                      << " bytes=" << byteCount << "\n";
            return true;
        }

        bool CookScatterAsset(const CookOptions& options, std::string& error)
        {
            std::filesystem::path inputPath, packagePath, manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }
            using NorvesLib::Core::Container::AnsiString;
            using NorvesLib::Core::Container::VariableArray;
            AnsiString logicalPath, entryName, cookedPackagePath;
            const AnsiString variant(options.Variant.empty() ? "default" : options.Variant.c_str());
            if (!NormalizeSkeletalManifestPath(AnsiString(options.LogicalPath.c_str()), logicalPath, error) ||
                !NormalizeSkeletalManifestPath(AnsiString(options.EntryName.c_str()), entryName, error) ||
                !ValidateSkeletalAsciiField(variant, error) ||
                !MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(), cookedPackagePath, error))
            {
                return false;
            }
            ScatterSpecCookResult result;
            AnsiString cookError;
            CookProvenanceSourceGuard guard;
            if (!guard.Open(options.Provenance, inputPath, cookError) ||
                !CookScatterSpecFile(inputPath, result, cookError))
            {
                error.assign(cookError.data(), cookError.size());
                return false;
            }
            guard.Close();
            if (!GuardGeneratedOutputs(packagePath, manifestPath, AssetKind::World, std::move(result.InputFiles), error))
            {
                return false;
            }
            const auto& missed = result.Stats.MissedEdits;
            if (result.Stats.AppliedEditCount || !missed.empty())
            {
                std::cout << "SCATTER_EDITS applied=" << result.Stats.AppliedEditCount << " missing=" << missed.size() << "\n";
            }
            for (const auto& miss : missed)
            {
                auto id = Core::Scatter::FormatScatterEditId(miss.Record);
                for (char& c : id)
                {
                    if (c == '\r' || c == '\n')
                    {
                        c = ' ';
                    }
                }
                auto message = id + " は対象なし。 " + Core::Scatter::DescribeScatterEditMissReason(miss.Reason);
                if (miss.Reason == Core::Scatter::ScatterEditMissReason::SpacingChanged)
                {
                    char digits[32];
                    const auto result = std::to_chars(digits, digits + sizeof(digits), miss.CurrentMinSpacingMeters);
                    message += "現在の min_spacing_m は ";
                    message.append(digits, static_cast<size_t>(result.ptr - digits));
                    message += " です。";
                }
                if (options.bStrictScatterEdits)
                {
                    if (!error.empty())
                    {
                        error += "\nエラー: ";
                    }
                    error.append(message.data(), message.size());
                }
                else
                {
                    std::cerr << "警告: " << message.c_str() << "\n";
                }
            }
            if (options.bStrictScatterEdits && !missed.empty())
            {
                return false;
            }
            uint64_t cookedHash = 0;
            VariableArray<uint8_t> packageBytes;
            constexpr auto EntryType = Core::Asset::CookedScatterFormatV0::PackageEntryType;
            if (!BuildSingleSkeletalEntryPackage(entryName, EntryType, result.Bytes, packageBytes, cookedHash, error))
            {
                return false;
            }
            Core::Asset::AssetCookedReference reference;
            reference.LogicalPath = logicalPath;
            reference.Kind = AssetKind::World;
            reference.SourceHash = result.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.Variant = variant;
            reference.Format = Core::Asset::CookedScatterFormatV0::ManifestFormat;
            reference.CookedPackage = cookedPackagePath;
            reference.EntryName = entryName;
            reference.EntryType = EntryType;
            reference.EntryTypeText = "Sct0";
            reference.CookedHash = cookedHash;
            reference.CookedHashHex = FormatAssetHashHex(cookedHash);
            reference.CookedVersion = 0;
            AnsiString manifestJson;
            ApplyCookProvenance(options.Provenance, reference);
            if (!BuildMergedManifestJson(manifestPath, {&reference, 1}, manifestJson, error) ||
                !WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error) ||
                !ValidateSkeletalManifestOutput(manifestPath, manifestJson, error) ||
                !ValidatePackageOutput(packagePath, ToStdString(entryName), EntryType,
                    std::vector<uint8_t>(result.Bytes.begin(), result.Bytes.end()), error))
            {
                return false;
            }
            std::cout << "SCATTER_COOKED chunks=" << result.ChunkCount << " species=" << result.SpeciesNames.size()
                      << " instances=" << result.InstanceCount << " bytes=" << result.Bytes.size() << " payload_hash=" << FormatAssetHashHex(result.PayloadHash).c_str() << "\n";
            for (size_t i = 0; i < result.SpeciesNames.size(); ++i)
            {
                std::cout << "SCATTER_SPECIES name=" << result.SpeciesNames[i].c_str()
                          << " instances=" << result.Stats.Species[i].InstanceCount << "\n";
                if (result.Stats.Species[i].bDensitySaturated)
                {
                    std::cerr << reinterpret_cast<const char*>(u8"警告: 散布の密度が飽和しました: ") << result.SpeciesNames[i].c_str() << "\n";
                }
            }
            return true;
        }

        bool CookWorldAsset(const CookOptions& options, std::string& error)
        {
            std::filesystem::path inputPath;
            std::filesystem::path packagePath;
            std::filesystem::path manifestPath;
            if (!MakeAbsolutePath(options.InputPath, inputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, packagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, manifestPath, error))
            {
                return false;
            }

            NorvesLib::Core::Container::VariableArray<uint8_t> specBytes;
            if (!ReadSkeletalBinaryFile(inputPath, specBytes, error))
            {
                return false;
            }

            const NorvesLib::Core::Container::AnsiString sourceLogicalPath(options.LogicalPath.c_str());
            const NorvesLib::Core::Container::AnsiString sourceEntryName(options.EntryName.c_str());
            const NorvesLib::Core::Container::AnsiString variant(options.Variant.empty() ? "default" : options.Variant.c_str());
            const NorvesLib::Core::Container::AnsiString format(options.Format.c_str());
            NorvesLib::Core::Container::AnsiString logicalPath;
            NorvesLib::Core::Container::AnsiString entryName;
            if (!NormalizeSkeletalManifestPath(sourceLogicalPath, logicalPath, error) ||
                !NormalizeSkeletalManifestPath(sourceEntryName, entryName, error) ||
                !ValidateSkeletalAsciiField(variant, error) ||
                !ValidateSkeletalAsciiField(format, error))
            {
                return false;
            }

            const auto cookStart = std::chrono::steady_clock::now();
            TerrainSpecCookResult terrainResult;
            NorvesLib::Core::Container::AnsiString terrainError;
            CookProvenanceSourceGuard guard;
            if (!guard.Open(options.Provenance, inputPath, terrainError) ||
                !CookTerrainSpecFile(inputPath, terrainResult, terrainError))
            {
                error.assign(terrainError.data(), terrainError.size());
                return false;
            }
            guard.Close();
            if (!GuardGeneratedOutputs(packagePath, manifestPath, AssetKind::World, std::move(terrainResult.InputFiles), error))
            {
                return false;
            }
            for (const auto& warning : terrainResult.Warnings)
            {
                std::cerr << "\xe8\xad\xa6\xe5\x91\x8a: " << TerrainWarningUtf8(warning) << "\n";
            }

            const std::filesystem::path manifestParent = manifestPath.parent_path();
            NorvesLib::Core::Container::AnsiString cookedPackagePath;
            if (!MakeSkeletalCookedPackageManifestPath(packagePath, manifestParent, cookedPackagePath, error))
            {
                return false;
            }

            using Core::Asset::CookedTerrainFormatV0::ProtectionRegionListSuffix;
            Core::Asset::AssetCookedReference references[2];
            auto& reference = references[0];
            reference.LogicalPath = logicalPath;
            reference.Kind = AssetKind::World;
            reference.SourceHash = terrainResult.SourceHash;
            reference.SourceHashHex = FormatAssetHashHex(reference.SourceHash);
            reference.Variant = variant;
            reference.Format = format;
            reference.CookedPackage = cookedPackagePath;
            reference.EntryName = entryName;
            reference.EntryType = NorvesLib::Core::Asset::CookedTerrainFormatV0::PackageEntryType;
            reference.EntryTypeText = "Trn0";
            reference.CookedVersion = 0;

            auto& list = references[1];
            list.LogicalPath = logicalPath + ProtectionRegionListSuffix;
            list.Kind = AssetKind::Raw;
            list.Variant = variant;

            const auto& listBytes = terrainResult.ProtectionRegionList;
            const Core::Asset::AssetCookedReference* removeKey = nullptr;
            ByteArray packageBytes;
            if (listBytes.empty())
            {
                if (!BuildSingleSkeletalEntryPackage(entryName, reference.EntryType, terrainResult.Build.NvtrnBytes,
                                                     packageBytes, reference.CookedHash, error))
                {
                    return false;
                }

                // 前に地形と一緒に焼いた一覧の行だけを manifest から消す。
                Core::Asset::AssetManifest manifest;
                if (!LoadExistingManifest(manifestPath, manifest, error))
                {
                    return false;
                }
                const auto oldWorld = manifest.Resolve(logicalPath, reference.Kind, variant);
                const auto oldList = manifest.Resolve(list.LogicalPath, list.Kind, variant);
                if (oldWorld.ShouldUseCooked() && oldList.ShouldUseCooked() &&
                    oldWorld.Reference.Format == Core::Asset::CookedTerrainFormatV0::ManifestFormat &&
                    oldWorld.Reference.EntryType == Core::Asset::CookedTerrainFormatV0::PackageEntryType &&
                    oldList.Reference.Format == "raw.v0" &&
                    oldList.Reference.EntryType == RawEntryType &&
                    oldList.Reference.EntryName == oldWorld.Reference.EntryName + ProtectionRegionListSuffix &&
                    oldWorld.Reference.CookedPackage == oldList.Reference.CookedPackage &&
                    oldWorld.Reference.SourceHash == oldList.Reference.SourceHash)
                {
                    removeKey = &list;
                }
            }
            else
            {
                list.SourceHash = reference.SourceHash;
                list.SourceHashHex = reference.SourceHashHex;
                list.Format = "raw.v0";
                list.CookedPackage = cookedPackagePath;
                list.EntryName = entryName + ProtectionRegionListSuffix;
                list.EntryType = RawEntryType;
                list.EntryTypeText = FormatAssetPackageFourCCText(RawEntryType);
                list.CookedVersion = 0;

                const PackWriterEntry entries[] =
                {
                    {entryName, reference.EntryType, terrainResult.Build.NvtrnBytes, PackCompression::None},
                    {list.EntryName, list.EntryType, listBytes, PackCompression::None}
                };
                PackLayout layout;
                if (!BuildPackLayout(entries, MinimumAlignment, layout, terrainError))
                {
                    error.assign(terrainError.data(), terrainError.size());
                    return false;
                }
                if (layout.PackageSize > packageBytes.max_size())
                {
                    error = "地形のパッケージが出力バッファの上限を超えています。";
                    return false;
                }
                packageBytes.resize(static_cast<size_t>(layout.PackageSize));
                if (!WritePackBytes(entries, layout, packageBytes, terrainError))
                {
                    error.assign(terrainError.data(), terrainError.size());
                    return false;
                }
                reference.CookedHash = layout.PayloadHashes[0];
                list.CookedHash = layout.PayloadHashes[1];
            }

            Core::Container::Span<Core::Asset::AssetCookedReference> incoming{references, listBytes.empty() ? 1u : 2u};
            for (auto& asset : incoming)
            {
                asset.CookedHashHex = FormatAssetHashHex(asset.CookedHash);
                ApplyCookProvenance(options.Provenance, asset);
            }
            Core::Container::AnsiString manifestJson;
            if (!BuildMergedManifestJson(manifestPath, incoming, manifestJson, error, removeKey, true))
            {
                return false;
            }
            if (!WriteSkeletalBinaryFile(packagePath, packageBytes, error) ||
                !WriteSkeletalTextFile(manifestPath, manifestJson, error))
            {
                return false;
            }
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - cookStart).count();
            size_t peakWorkingSetBytes = 0;
#if defined(_WIN32)
            PROCESS_MEMORY_COUNTERS memoryCounters{};
            memoryCounters.cb = sizeof(memoryCounters);
            if (!GetProcessMemoryInfo(GetCurrentProcess(), &memoryCounters, sizeof(memoryCounters)))
            {
                error = "failed to get peak working set size";
                return false;
            }
            peakWorkingSetBytes = memoryCounters.PeakWorkingSetSize;
#endif
            if (!ValidateSkeletalManifestOutput(manifestPath, manifestJson, error) ||
                !ValidateWorldAssetSystemOutput(
                    manifestPath, manifestJson, logicalPath, variant, terrainResult.Build.NvtrnBytes, error))
            {
                return false;
            }

            if (!listBytes.empty())
            {
                Core::Asset::AssetManifest manifest;
                Core::Container::AnsiString root;
                if (!EncodeCookPathUtf8(manifestParent, root))
                {
                    error = "地形の出力先のパスを UTF-8 に変換できません。";
                    return false;
                }
                if (!LoadExistingManifest(manifestPath, manifest, error))
                {
                    return false;
                }
                AssetSystem system(root);
                system.SetManifest(manifest);
                const auto resolved = system.ResolveAsset(list.LogicalPath, list.Kind, list.Variant);
                if (resolved.Status != AssetResolveStatus::SuccessCooked || !resolved.UsedCooked() ||
                    !CompareSkeletalBytes(resolved.Blob.GetData(), resolved.Blob.GetSize(), listBytes))
                {
                    error = "書き出した保護領域の一覧をマニフェストから正しく読み込めません。";
                    return false;
                }
            }

            std::cerr << "AssetCook wrote world package=\"" << packagePath.generic_string()
                      << "\" manifest=\"" << manifestPath.generic_string()
                      << "\" spec_bytes=" << specBytes.size()
                      << " nvtrn_bytes=" << terrainResult.Build.NvtrnBytes.size()
                      << " source=" << terrainResult.SourceWidth << "x" << terrainResult.SourceHeight
                      << " bit_depth=" << terrainResult.SourceBitDepth
                      << " tiles=" << terrainResult.Build.TileCountX << "x" << terrainResult.Build.TileCountZ
                      << " lods=" << terrainResult.Build.LodCount
                      << " height_min_m=" << terrainResult.Build.HeightMinM
                      << " height_max_m=" << terrainResult.Build.HeightMaxM
                      << " source_hash=" << reference.SourceHashHex.c_str()
                      << " cooked_hash=" << reference.CookedHashHex.c_str()
                      << " elapsed_ms=" << elapsedMs
                      << " peak_working_set_bytes=" << peakWorkingSetBytes;
            if (!listBytes.empty())
            {
                std::cerr << " protection_list_bytes=" << listBytes.size();
            }
            std::cerr << "\n";
            return true;
        }
    }
    namespace Detail
    {
        bool ValidateSingleCookOutputs(const std::filesystem::path& package, const std::filesystem::path& manifest,
                                       std::filesystem::path& packagePath, std::filesystem::path& manifestPath,
                                       std::string& error)
        {
            const auto prepare = [&](const std::filesystem::path& argument, const char* option,
                                     std::filesystem::path& path, SingleCookOutput& output)
            {
                if (!argument.has_filename() || argument.filename() == "." || argument.filename() == "..")
                {
                    error = "ファイル名がありません。";
                }
                else if (!MakeAbsolutePath(argument, path, error))
                {
                    error = "絶対パスを確認できません。";
                }
                else if (CheckCookOutput(path, output, error))
                {
                    return true;
                }
                error += option;
                error += " に別のファイルのパスを指定してください。";
                return false;
            };
            SingleCookOutput packageOutput, manifestOutput;
            if (!prepare(package, "--out", packagePath, packageOutput) ||
                !prepare(manifest, "--manifest", manifestPath, manifestOutput))
            {
                error = "--out「" + DescribeCookPath(package) + "」、--manifest「" + DescribeCookPath(manifest) +
                        "」を指定できません。" + error;
                return false;
            }
            std::error_code ec;
            const bool bSameFile = SameCookOutputPath(packageOutput.Path, manifestOutput.Path) ||
                (std::filesystem::exists(packageOutput.Status) && std::filesystem::exists(manifestOutput.Status) &&
                 std::filesystem::equivalent(packageOutput.Path, manifestOutput.Path, ec));
            if (ec)
            {
                error = "--out " + DescribeCookPath(package) + " と --manifest " + DescribeCookPath(manifest) +
                        " が同じファイルか確認できません。パスとアクセス権を確認してください。";
                return false;
            }
            return GuardCookOutputPair(packageOutput.Path, manifestOutput.Path, package, manifest, bSameFile, error);
        }

        bool GuardSingleCookInputs(const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                                   AssetKind kind, const Core::Container::VariableArray<std::filesystem::path>& inputs,
                                   std::string& error)
        {
            Core::Container::VariableArray<std::filesystem::path> absoluteInputs;
            for (const auto& input : inputs)
            {
                if (!input.empty() && !MakeAbsolutePath(input, absoluteInputs.emplace_back(), error))
                {
                    return false;
                }
            }
            return absoluteInputs.empty() ||
                   GuardGeneratedOutputs(packagePath, manifestPath, kind, std::move(absoluteInputs), error);
        }

        bool MakeCachePackagePath(const std::filesystem::path& package, const std::filesystem::path& parent,
                                  Core::Container::AnsiString& relative, Core::Container::AnsiString& outError)
        {
            std::string value, error;
            if (!MakeCookedPackageManifestPath(package, parent, value, error))
            {
                outError = Core::Container::AnsiString(Core::Container::AnsiStringView(error.data(), error.size()));
                return false;
            }
            relative = Core::Container::AnsiString(Core::Container::AnsiStringView(value.data(), value.size()));
            return true;
        }
        static CookOptions MakeCookOptions(const SingleAssetCookRequest& request, bool bIncludeOutputPaths)
        {
            CookOptions options;
            options.Usage = request.Usage;
            options.bHasLuminanceScaleNits = request.bHasLuminanceScaleNits;
            options.LuminanceScaleNits = request.LuminanceScaleNits;
            options.Quality = request.Quality;
            options.Generate = request.Generate;
            options.FluidLiquidThreads = request.FluidLiquidThreads;
            options.OrmAoPath = request.OrmAoPath;
            options.OrmRoughnessPath = request.OrmRoughnessPath;
            options.OrmMetallicPath = request.OrmMetallicPath;
            options.OrmOcclusionPath = request.OrmOcclusionPath;
            options.bFlipNormalY = request.bFlipNormalY;
            options.bHasHeightRange = request.bHasHeightRange;
            options.HeightRangeMin = request.HeightRangeMin;
            options.HeightRangeMax = request.HeightRangeMax;
            options.bRequire16Bit = request.bRequire16Bit;
            options.FallbackMinTriangles = request.FallbackMinTriangles;
            options.DagRootMaxClusters = request.DagRootMaxClusters;
            options.InputPath = request.InputPath;
            options.Provenance = request.Provenance;
            if (bIncludeOutputPaths)
            {
                options.PackagePath = request.PackagePath;
                options.ManifestPath = request.ManifestPath;
            }
            options.ReferenceManifestPaths = request.ReferenceManifestPaths;
            options.MaterialTextures = request.MaterialTextures;
            options.LogicalPath = ToStdString(request.LogicalPath);
            options.Kind = ToStdString(request.Kind);
            options.EntryName = ToStdString(request.EntryName);
            options.EntryTypeText = ToStdString(request.EntryTypeText);
            options.Format = ToStdString(request.Format);
            options.Variant = ToStdString(request.Variant);
            options.ImportSettings.OverridePath = request.ImportSettingsOverridePath;
            options.ImportSettings.bDisabled = request.bNoSidecar;
            options.ImportSettings.AssetSetEmission = request.AssetSetEmission;
            options.ImportSettings.bRequired = request.bRequireSidecar;
            options.ImportSettings.bUncompressedModelTextures = request.bUncompressedModelTextures;
            options.ImportSettings.bReferenceExternalModelImages = request.bReferenceExternalModelImages;
            options.bSkipIfUnchanged = request.bSkipIfUnchanged;
            options.bStrictScatterEdits = request.bStrictScatterEdits;
            options.SkeletalImport.Decode = request.SkeletalDecode;
            options.ClipOptimize = request.ClipOptimize;
            options.Video = request.Video;
            options.RoleProfile = request.RoleProfile;
            return options;
        }

        CookOptions MakeLegacyCookOptions(const SingleAssetCookRequest& request)
        {
            return MakeCookOptions(request, true);
        }

        bool NormalizeCacheCookRequest(const SingleAssetCookRequest& request, SingleAssetCookRequest& out,
                                       Core::Container::AnsiString& outError)
        {
            if (request.bUncompressedModelTextures &&
                HasUnsupportedModelTextureTarget(request.Format, request.RoleProfile))
            {
                outError = ModelTexturesSkeletalError;
                return false;
            }
            if (request.bReferenceExternalModelImages &&
                !CanReferenceExternalModelImages(request.Format, request.RoleProfile))
            {
                outError = ExternalImagesFormatError;
                return false;
            }
            if ((request.Kind == "model" || request.Kind == "animation") &&
                RejectFbxModelSourceFile(request.InputPath, outError))
            {
                return false;
            }
            std::string clipError;
            if (!ValidateClipOptimizeOptions(request.ClipOptimize, clipError))
            {
                outError = Core::Container::AnsiString(Core::Container::AnsiStringView(clipError.data(), clipError.size()));
                return false;
            }
            const bool bRetargetClip = HasRigRetarget(request) && request.Kind == "animation" &&
                                       request.Format == "nvskel.v1.clips";
            const bool bRoleClip = HasSkeletalRoleFileRequest(request.RoleProfile) && request.Kind == "model" &&
                                   IsSupportedSkeletalCookFormat(request.Format);
            if ((request.ClipOptimize.bEnabled || request.ClipOptimize.bAnyLimitGiven ||
                 request.ClipOptimize.bReportGiven || !request.ClipOptimize.ReportPath.empty()) &&
                !bRetargetClip && !bRoleClip)
            {
                outError = Utf8Text(u8"この管理付き cook ではクリップ最適化に対応していません");
                return false;
            }
            if (!request.Usage.empty() || !request.Generate.empty() || request.FallbackMinTriangles != 0 ||
                request.DagRootMaxClusters != 0 ||
                request.Format == LodGraphFormat)
            {
                outError = "usage_and_lodgraph_managed_cache_not_supported";
                return false;
            }
            if (!ValidateReferenceManifestKind(request, outError))
            {
                return false;
            }
            if (IsRigSingleFormat(request.Format))
            {
                return NormalizeRigSingleRequest(request, out, outError);
            }
            if (HasRigRetarget(request))
            {
                outError = "retarget_requires_clipbank_v1";
                return false;
            }
            if (HasSkeletalRoleFileRequest(request.RoleProfile) && !ValidateSkeletalRoleFileRequest(request, outError))
            {
                return false;
            }
            auto options = MakeLegacyCookOptions(request);
            options.bSkipIfUnchanged = false;
            std::string error, logical, entry, type;
            AssetPackageFourCC parsedType = 0;
            const auto finish = [&](bool bSuccess)
            {
                outError = Core::Container::AnsiString(Core::Container::AnsiStringView(error.data(), error.size()));
                return bSuccess;
            };
            if (!ValidateCookOptions(options, error) ||
                !MakeAbsolutePath(options.InputPath, options.InputPath, error) ||
                !MakeAbsolutePath(options.PackagePath, options.PackagePath, error) ||
                !MakeAbsolutePath(options.ManifestPath, options.ManifestPath, error) ||
                (!options.ImportSettings.OverridePath.empty() &&
                 !MakeAbsolutePath(options.ImportSettings.OverridePath, options.ImportSettings.OverridePath, error)) ||
                !NormalizeManifestPathField("logical_path", options.LogicalPath, logical, error) ||
                !NormalizeManifestPathField("entry_name", options.EntryName, entry, error) ||
                !ValidateAsciiJsonField("variant", options.Variant, error) ||
                !ValidateAsciiJsonField("format", options.Format, error) ||
                !ParseEntryType(options.EntryTypeText, parsedType, type, error))
            {
                return finish(false);
            }
            for (auto& path : options.ReferenceManifestPaths)
            {
                if (!MakeAbsolutePath(path, path, error))
                {
                    return finish(false);
                }
            }
            for (auto& texture : options.MaterialTextures)
            {
                if (!MakeAbsolutePath(texture.SourcePath, texture.SourcePath, error))
                {
                    return finish(false);
                }
            }
            options.LogicalPath = std::move(logical);
            options.EntryName = std::move(entry);
            options.EntryTypeText = std::move(type);
            // 非骨格で使われない設定は正規化時に除く。単体CLIの挙動は変更しない。
            if (!IsSupportedSkeletalCookFormat(options.Format))
            {
                options.SkeletalImport.Decode = {};
            }
            if (options.RoleProfile.bEnabled)
            {
                if (!MakeAbsolutePath(options.RoleProfile.BvhPath, options.RoleProfile.BvhPath, error) ||
                    !MakeAbsolutePath(options.RoleProfile.ProfilePath, options.RoleProfile.ProfilePath, error))
                {
                    return finish(false);
                }
            }
            out = MakeSingleCookRequest(options);
            out.AssetSetEmission = request.AssetSetEmission;
            out.bUncompressedModelTextures = request.bUncompressedModelTextures;
            out.bReferenceExternalModelImages = request.bReferenceExternalModelImages;
            out.ClipJointNodes = request.ClipJointNodes;
            return finish(true);
        }

        static bool ValidateCookOptionsImpl(const CookOptions& outOptions, bool bRequireOutputPaths, std::string& error)
        {
            if (outOptions.bStrictScatterEdits &&
                (outOptions.Kind != "world" || outOptions.Format != Core::Asset::CookedScatterFormatV0::ManifestFormat))
            {
                error = "--strict は散布（--kind world --format nvsct.v0.inst16）にだけ指定できます";
                return false;
            }
            if (!ValidateReferenceManifestKind(outOptions, error))
            {
                return false;
            }
            const bool hasOrm = outOptions.FirstOrmPath() != nullptr;
            const bool separateOrm = outOptions.Usage == "orm" && hasOrm && outOptions.InputPath.empty();
            const bool bEnvironment = outOptions.Kind == "environment";
            if (outOptions.bHasLuminanceScaleNits && !bEnvironment)
            {
                error = "--luminance-scale-nits は --kind environment のときだけ指定できます。";
                return false;
            }
            const bool bValidQuality = outOptions.Quality.empty() || outOptions.Quality == "fast" ||
                                       outOptions.Quality == "normal" || outOptions.Quality == "best";
            if (bEnvironment)
            {
                if (hasOrm || !outOptions.Usage.empty() || outOptions.bFlipNormalY ||
                    outOptions.bHasHeightRange || outOptions.bRequire16Bit)
                {
                    error = "--kind environment では --usage・--orm-*・--flip-normal-y・--height-range・--require-16bit は指定できません。";
                    return false;
                }
                if (!bValidQuality)
                {
                    error = "--quality は fast・normal・best のどれかです";
                    return false;
                }
                if (outOptions.bHasLuminanceScaleNits &&
                    (!std::isfinite(outOptions.LuminanceScaleNits) || outOptions.LuminanceScaleNits < 0.0f))
                {
                    error = "--luminance-scale-nits には 0 以上の有限な数を指定してください。";
                    return false;
                }
            }
            else if (outOptions.Usage.empty())
            {
                if (hasOrm || !outOptions.Quality.empty() || outOptions.bFlipNormalY ||
                    outOptions.bHasHeightRange || outOptions.bRequire16Bit)
                {
                    error = "テクスチャ用途を --usage で指定してください";
                    return false;
                }
            }
            else
            {
                TextureUsage usage;
                if (!ParseTextureUsage(outOptions.Usage, usage))
                {
                    error = "--usage は albedo・normal・orm・single・height16・hdr・rg16 のどれかです";
                    return false;
                }
                if (outOptions.bHasHeightRange &&
                    (usage != TextureUsage::Height16 || !std::isfinite(outOptions.HeightRangeMin) ||
                     !std::isfinite(outOptions.HeightRangeMax) || outOptions.HeightRangeMin >= outOptions.HeightRangeMax))
                {
                    error = "--height-range は --usage height16 で有限の min < max を指定してください";
                    return false;
                }
                if (outOptions.bRequire16Bit && usage != TextureUsage::Height16 && usage != TextureUsage::Rg16)
                {
                    error = "--require-16bit は --usage height16 か --usage rg16 と一緒に指定してください";
                    return false;
                }
                TextureFormatOverride formatOverride;
                if (outOptions.Kind != "texture" ||
                    !ResolveTextureUsageFormat(usage, {outOptions.Format.data(), outOptions.Format.size()}, formatOverride) ||
                    !bValidQuality ||
                    (outOptions.bFlipNormalY && usage != TextureUsage::Normal) ||
                    (hasOrm && (usage != TextureUsage::Orm || !outOptions.InputPath.empty())))
                {
                    error = "テクスチャ用途と形式・品質・入力の指定が一致しません";
                    return false;
                }
            }
            const bool bMeshSequence = outOptions.Kind == "world" &&
                                       outOptions.Format == Core::Asset::CookedMeshSequenceFormatV0::ManifestFormat;
            const bool bFluidLiquid = IsFluidLiquidGenerate(outOptions.Generate);
            if (outOptions.FluidLiquidThreads && !bFluidLiquid)
            {
                error = "--threads は --generate fluid-liquid:<記述のパス> のときだけ指定できます。";
                return false;
            }
            if (bFluidLiquid && !bMeshSequence)
            {
                error = "液体の生成には --kind world と --format nvvat.v0 を指定してください。";
                return false;
            }
            if (bFluidLiquid && HasImportArguments(outOptions.ImportSettings))
            {
                error = "液体の生成には取り込み設定を指定できません。";
                return false;
            }
            const bool lodGraph = outOptions.Format == LodGraphFormat;
            uint32_t terrainTileX = 0;
            uint32_t terrainTileZ = 0;
            TerrainTileSource terrainSource = TerrainTileSource::Procedural;
            const bool bKnownGenerate =
                outOptions.Generate == "displaced-sphere" ||
                TryParseTerrainTileGenerate(NorvesLib::Core::Container::AnsiStringView(outOptions.Generate),
                                            terrainTileX, terrainTileZ, terrainSource);
            if ((!outOptions.Generate.empty() && !bFluidLiquid && (!bKnownGenerate || !lodGraph || outOptions.Kind != "model")) ||
                (outOptions.FallbackMinTriangles && !lodGraph) || outOptions.FallbackMinTriangles > 1000000 ||
                (outOptions.DagRootMaxClusters && !lodGraph) || outOptions.DagRootMaxClusters > 1000 ||
                (outOptions.bSkipIfUnchanged && (lodGraph || !outOptions.Generate.empty())) ||
                (!outOptions.Generate.empty() && HasImportArguments(outOptions.ImportSettings)))
            {
                error = "LOD 生成の形式・引数が不正、または未対応の増分指定です";
                return false;
            }
            if ((outOptions.InputPath.empty() && !separateOrm) ||
                (bRequireOutputPaths && (outOptions.PackagePath.empty() || outOptions.ManifestPath.empty())) ||
                outOptions.LogicalPath.empty() || outOptions.Kind.empty() ||
                outOptions.EntryName.empty() || outOptions.EntryTypeText.empty() || outOptions.Format.empty() ||
                (outOptions.Variant.empty() && outOptions.Kind != "world" && !bEnvironment))
            {
                error = "必須の引数が足りません。";
                return false;
            }

            if (!ValidateClipOptimizeOptions(outOptions.ClipOptimize, error)) return false;
            if (outOptions.ClipOptimize.bEnabled &&
                (outOptions.Kind != "model" || !IsSupportedSkeletalCookFormat(outOptions.Format)))
            {
                error = Utf8Text(u8"クリップ最適化は旧形式の骨格モデル cook にのみ指定できます");
                return false;
            }

            const char* skeletalError = nullptr;
            if (!NorvesLib::Tools::AssetCook::ValidateSkeletalArguments(outOptions.SkeletalImport,
                outOptions.Kind == "model" && NorvesLib::Tools::AssetCook::IsSupportedSkeletalCookFormat(outOptions.Format), skeletalError))
            {
                error = skeletalError;
                return false;
            }

            if (outOptions.Kind != "model" && outOptions.bSkipIfUnchanged)
            {
                error = "--skip-if-unchanged は --kind model の場合だけ指定できます。";
                return false;
            }
            if (outOptions.Kind != "model" && outOptions.Kind != "audio" && !bMeshSequence &&
                HasImportArguments(outOptions.ImportSettings))
            {
                error = "--import-settings・--no-sidecar・--require-sidecar は、"
                        "--kind model、--kind audio、または --kind world --format nvvat.v0 の場合だけ指定できます。";
                return false;
            }

            if (outOptions.ImportSettings.bUncompressedModelTextures &&
                (bMeshSequence || HasUnsupportedModelTextureTarget(outOptions.Format, outOptions.RoleProfile)))
            {
                error = ModelTexturesSkeletalError;
                return false;
            }
            if (outOptions.ImportSettings.bReferenceExternalModelImages &&
                !CanReferenceExternalModelImages(outOptions.Format, outOptions.RoleProfile))
            {
                error = ExternalImagesFormatError;
                return false;
            }

            if (outOptions.Kind == "raw")
            {
                if (outOptions.Format != "raw.v0")
                {
                    error = "--kind raw には --format raw.v0 を指定してください。";
                    return false;
                }
            }
            else if (bEnvironment)
            {
                if (outOptions.Format != Core::Asset::CookedEnvironmentFormatV0::ManifestFormat ||
                    outOptions.EntryTypeText != Core::Asset::CookedEnvironmentFormatV0::EntryTypeText)
                {
                    error = "--kind environment には --format nvenv.v0.equirect と --entry-type Tex0 を指定してください。";
                    return false;
                }
            }
            else if (outOptions.Kind == "texture")
            {
                if (outOptions.Usage.empty() &&
                    !NorvesLib::Tools::AssetCook::IsSupportedTextureCookFormat(outOptions.Format))
                {
                    error = "テクスチャの形式 --format " + outOptions.Format + " には対応していません。";
                    return false;
                }

                if (outOptions.EntryTypeText != "Tex0")
                {
                    error = "--kind texture には --entry-type Tex0 を指定してください。";
                    return false;
                }
            }
            else if (outOptions.Kind == "model")
            {
                const bool bStaticMeshFormat = NorvesLib::Tools::AssetCook::IsSupportedMeshCookFormat(outOptions.Format);
                const bool bSkeletalFormat = NorvesLib::Tools::AssetCook::IsSupportedSkeletalCookFormat(outOptions.Format);
                if (!bStaticMeshFormat && !bSkeletalFormat)
                {
                    error = "--kind model では、対応する nvmesh または nvskel の形式を --format で指定してください。";
                    return false;
                }

                if (bStaticMeshFormat && outOptions.EntryTypeText != "Msh0")
                {
                    error = "--kind model には --entry-type Msh0 を指定してください。";
                    return false;
                }

                if (bSkeletalFormat && outOptions.EntryTypeText != "Skl0")
                {
                    error = "--kind model で --format に骨格モデルの形式を指定する場合は、--entry-type Skl0 を指定してください。";
                    return false;
                }
            }
            else if (outOptions.Kind == "material")
            {
                if (outOptions.Format != Core::Asset::CookedFurMaterialFormatV0::ManifestFormat ||
                    outOptions.EntryTypeText != "Mat0")
                {
                    error = Utf8Text(u8"--kind material には --format nvmat.v0.fur と --entry-type Mat0 を指定してください");
                    return false;
                }
            }
            else if (outOptions.Kind == "audio")
            {
                if (!NorvesLib::Tools::AssetCook::IsSupportedAudioCookFormat(outOptions.Format))
                {
                    error = "audio_unsupported_format: 音声の形式 --format " + outOptions.Format + " には対応していません。";
                    return false;
                }
                const bool bV1 = outOptions.Format == Core::Asset::CookedAudioFormatV1::ManifestFormatPcm16 ||
                                 outOptions.Format == Core::Asset::CookedAudioFormatV1::ManifestFormatVorbis;
                const char* entryType = bV1 ? "Aud1" : "Aud0";
                if (outOptions.EntryTypeText != entryType)
                {
                    error = "audio_entry_type_mismatch: --format " + outOptions.Format +
                            " には --entry-type " + entryType + " を指定してください。";
                    return false;
                }
            }
            else if (outOptions.Kind == "video")
            {
                if (!IsSupportedVideoCookFormat(outOptions.Format))
                {
                    error = "--kind video には --format nvvid.v0.av1.yuv420p10 を指定してください。";
                    return false;
                }
                if (outOptions.EntryTypeText != "Vid0")
                {
                    error = "--kind video には --entry-type Vid0 を指定してください。";
                    return false;
                }
                Core::Container::AnsiString videoError;
                if (!ValidateVideoCookSettings(outOptions.Video, videoError))
                {
                    error.assign(videoError.data(), videoError.size());
                    return false;
                }
            }
            else if (outOptions.Kind == "world")
            {
                if (outOptions.Format == Core::Asset::CookedScatterFormatV0::ManifestFormat)
                {
                    if (outOptions.EntryTypeText != "Sct0")
                    {
                        error = "--format nvsct.v0.inst16 には --entry-type Sct0 を指定してください";
                        return false;
                    }
                    return true;
                }
                if (outOptions.Format == Core::Asset::CookedGrassFieldFormatV0::ManifestFormat)
                {
                    if (outOptions.EntryTypeText != "Gfd0")
                    {
                        error = "--format nvgfld.v0 には --entry-type Gfd0 を指定してください";
                        return false;
                    }
                    return true;
                }
                if (bMeshSequence)
                {
                    if (outOptions.EntryTypeText != "Vat0")
                    {
                        error = "--format nvvat.v0 には --entry-type Vat0 を指定してください。";
                        return false;
                    }
                    return true;
                }
                if (outOptions.Format != NorvesLib::Core::Asset::CookedTerrainFormatV0::ManifestFormat)
                {
                    error = "--kind world の --format には nvtrn.v0.height16、nvgfld.v0、nvsct.v0.inst16、"
                            "nvnav.v0、nvvat.v0 のいずれかを指定してください。";
                    return false;
                }
                if (outOptions.EntryTypeText != "Trn0")
                {
                    error = "--kind world には --entry-type Trn0 を指定してください。";
                    return false;
                }
            }
            else
            {
                error = Utf8Text(u8"--kind には raw、texture、environment、model、audio、material、video、world のいずれかを指定してください。");
                return false;
            }

            return true;
        }

        bool ValidateCookOptions(const CookOptions& outOptions, std::string& error)
        {
            return ValidateCookOptionsImpl(outOptions, true, error);
        }

        SingleAssetCookRequest MakeSingleCookRequest(const CookOptions& options)
        {
            SingleAssetCookRequest request;
            request.Usage = options.Usage;
            request.bHasLuminanceScaleNits = options.bHasLuminanceScaleNits;
            request.LuminanceScaleNits = options.LuminanceScaleNits;
            request.Quality = options.Quality;
            request.Generate = options.Generate;
            request.FluidLiquidThreads = options.FluidLiquidThreads;
            request.OrmAoPath = options.OrmAoPath;
            request.OrmRoughnessPath = options.OrmRoughnessPath;
            request.OrmMetallicPath = options.OrmMetallicPath;
            request.OrmOcclusionPath = options.OrmOcclusionPath;
            request.bFlipNormalY = options.bFlipNormalY;
            request.bHasHeightRange = options.bHasHeightRange;
            request.HeightRangeMin = options.HeightRangeMin;
            request.HeightRangeMax = options.HeightRangeMax;
            request.bRequire16Bit = options.bRequire16Bit;
            request.FallbackMinTriangles = options.FallbackMinTriangles;
            request.DagRootMaxClusters = options.DagRootMaxClusters;
            request.InputPath = options.InputPath;
            request.Provenance = options.Provenance;
            request.PackagePath = options.PackagePath;
            request.ManifestPath = options.ManifestPath;
            request.ReferenceManifestPaths = options.ReferenceManifestPaths;
            request.MaterialTextures = options.MaterialTextures;
            const auto copy = [](const std::string& value)
            {
                return Core::Container::AnsiString(Core::Container::AnsiStringView(value.data(), value.size()));
            };
            request.LogicalPath = copy(options.LogicalPath);
            request.Kind = copy(options.Kind);
            request.EntryName = copy(options.EntryName);
            request.EntryTypeText = copy(options.EntryTypeText);
            request.Format = copy(options.Format);
            request.Variant = copy(options.Variant);
            request.ImportSettingsOverridePath = options.ImportSettings.OverridePath;
            request.bNoSidecar = options.ImportSettings.bDisabled;
            request.AssetSetEmission = options.ImportSettings.AssetSetEmission;
            request.bRequireSidecar = options.ImportSettings.bRequired;
            request.bUncompressedModelTextures = options.ImportSettings.bUncompressedModelTextures;
            request.bReferenceExternalModelImages = options.ImportSettings.bReferenceExternalModelImages;
            request.bSkipIfUnchanged = options.bSkipIfUnchanged;
            request.bStrictScatterEdits = options.bStrictScatterEdits;
            request.SkeletalDecode = options.SkeletalImport.Decode;
            request.ClipOptimize = options.ClipOptimize;
            request.Video = options.Video;
            request.RoleProfile = options.RoleProfile;
            return request;
        }

    }
    bool Detail::GuardClipReportRequest(const SingleAssetCookRequest& request,
                                        const CookDependencySnapshot& dependencies,
                                        Core::Container::AnsiString& outError)
    {
        if (!request.ClipOptimize.bEnabled || request.ClipOptimize.ReportPath.empty()) return true;
        const auto options = MakeLegacyCookOptions(request);
        std::string error;
        const auto safe = [&](const std::filesystem::path& path)
        {
            return GuardClipReport(options, path, request.PackagePath, request.ManifestPath, error);
        };
        const auto fail = [&]()
        {
            outError = Core::Container::AnsiString(Core::Container::AnsiStringView(error.data(), error.size()));
            return false;
        };
        if (!safe(request.InputPath)) return fail();
        for (const auto& file : dependencies.Files)
        {
            if (!file.Path.empty() && !safe(file.Path)) return fail();
        }
        if (HasRigRetarget(request))
        {
            auto motionReport = request.PackagePath;
            motionReport.replace_extension(".motion_report.json");
            if (!safe(motionReport)) return fail();
        }
        return true;
    }

    static bool ValidateSingleAssetRequest(const SingleAssetCookRequest& request, Core::Container::AnsiString& outError)
    {
        if (request.bUncompressedModelTextures &&
            HasUnsupportedModelTextureTarget(request.Format, request.RoleProfile))
        {
            outError = ModelTexturesSkeletalError;
            return false;
        }
        if (request.bReferenceExternalModelImages &&
            !CanReferenceExternalModelImages(request.Format, request.RoleProfile))
        {
            outError = ExternalImagesFormatError;
            return false;
        }
        if (request.Kind != "video" &&
            (!request.Video.AudioLogicalPath.empty() || request.Video.AudioOffsetMicroseconds != 0))
        {
            outError = "--audio-logical と --audio-offset-us は --kind video のときだけ指定できます。";
            return false;
        }
        if ((request.Kind == "model" || request.Kind == "animation") &&
            RejectFbxModelSourceFile(request.InputPath, outError))
        {
            return false;
        }
        std::string clipError;
        const bool bRetargetClip = Detail::HasRigRetarget(request) && request.Kind == "animation" &&
                                   request.Format == "nvskel.v1.clips";
        const bool bSkeletalModel = request.Kind == "model" && IsSupportedSkeletalCookFormat(request.Format);
        if (!ValidateClipOptimizeOptions(request.ClipOptimize, clipError) ||
            (request.ClipOptimize.bEnabled && !bSkeletalModel && !bRetargetClip))
        {
            if (clipError.empty())
            {
                clipError = Utf8Text(u8"クリップ最適化は骨格モデルまたはリターゲットしたクリップの cook で指定してください");
            }
            outError = Core::Container::AnsiString(Core::Container::AnsiStringView(clipError.data(), clipError.size()));
            return false;
        }
        return ValidateReferenceManifestKind(request, outError);
    }

    bool CookAssetPayloads(const SingleAssetCookRequest& request, AssetPayloadCookResult& out,
                           Core::Container::AnsiString& outError)
    {
        if (request.Kind == "model")
        {
            if (!ValidateSingleAssetRequest(request, outError))
            {
                return false;
            }
            if (HasSkeletalRoleFileRequest(request.RoleProfile) || Detail::HasRigRetarget(request) ||
                !request.RetargetReportPath.empty())
            {
                outError = "メモリ上では役割別の骨格とリターゲットに対応していません。";
                return false;
            }
            if (!IsSupportedMeshCookFormat(request.Format) && !IsSupportedSkeletalCookFormat(request.Format))
            {
                outError = "メモリ上で焼けるモデルの形式は nvmesh の静的モデルと nvskel.v0 の骨格モデルです。";
                return false;
            }
            if (request.ClipOptimize.bReportGiven || !request.ClipOptimize.ReportPath.empty())
            {
                outError = "メモリ上で焼くときは --clip-report でファイルを出力できません。";
                return false;
            }
        }
        else if (request.Kind != "raw" && request.Kind != "texture" && request.Kind != "audio")
        {
            outError = "メモリ上で焼ける資産の種別は raw、texture、audio、model です。";
            return false;
        }
        if (request.bSkipIfUnchanged)
        {
            outError = "出力先がないため、--skip-if-unchanged で前回の結果と比較できません。";
            return false;
        }

        const auto options = Detail::MakeCookOptions(request, false);
        AssetPayloadCookResult result;
        std::string error;
        std::filesystem::path inputPath;
        if (!Detail::ValidateCookOptionsImpl(options, false, error) ||
            (!options.InputPath.empty() && !Detail::MakeAbsolutePath(options.InputPath, inputPath, error)))
        {
            outError = error;
            return false;
        }
        if (!inputPath.empty())
        {
            result.InputFiles.push_back(inputPath);
        }

        auto& payload = result.Payloads.emplace_back();
        bool bSucceeded = false;
        if (options.Kind == "raw")
        {
            bSucceeded = CookRawPayload(options, inputPath, payload, error);
        }
        else if (options.Kind == "texture")
        {
            TexturePayloadInfo info;
            bSucceeded = CookTexturePayload(options, inputPath, payload, info, result.InputFiles, error);
        }
        else if (options.Kind == "audio")
        {
            Core::AssetImport::LoadedAudioImportSettings loaded;
            if (!LoadAudioSettings(options, inputPath, loaded, error) ||
                (loaded.bPresent && !Detail::MakeAbsolutePath(loaded.Path, result.InputFiles.emplace_back(), error)))
            {
                outError = error;
                return false;
            }
            AudioPayloadInfo info;
            bSucceeded = CookAudioPayload(options, inputPath, loaded, payload, info, error);
        }
        else if (options.Kind == "model")
        {
            bSucceeded = CookModelPayloads(options, inputPath, result, error);
        }

        outError = error;
        if (bSucceeded)
        {
            for (auto& item : result.Payloads)
            {
                ApplyCookProvenance(request.Provenance, item.Reference);
            }
            out = std::move(result);
        }
        return bSucceeded;
    }

    bool CookSingleAsset(const SingleAssetCookRequest& request, Core::Container::AnsiString& outError,
                         SingleAssetCookDiagnostics* outDiagnostics)
    {
        if (outDiagnostics)
        {
            *outDiagnostics = {};
        }
        if (!ValidateSingleAssetRequest(request, outError))
        {
            return false;
        }
        if (request.Provenance.bFilePresent)
        {
            const auto safe = [&](const std::filesystem::path& path)
            {
                std::error_code ec;
                if (SameMaterialFile(path, request.Provenance.FilePath, ec) || ec)
                {
                    outError = ec ? "生成元の記録ファイルと出力先のパスを確認できません。"
                                  : "生成元の記録ファイルと同じファイルを出力先に指定できません。";
                    return false;
                }
                return true;
            };
            if (!safe(request.PackagePath) || !safe(request.ManifestPath) ||
                (!request.ClipOptimize.ReportPath.empty() && !safe(request.ClipOptimize.ReportPath)))
            {
                return false;
            }
        }
        auto* outSkeletal = outDiagnostics ? &outDiagnostics->Skeletal : nullptr;
        if (Detail::IsRigSingleFormat(request.Format))
        {
            return Detail::CookRigSingleAsset(request, outError, outSkeletal);
        }
        if (Detail::HasRigRetarget(request))
        {
            outError = "retarget_requires_clipbank_v1";
            return false;
        }
        if (HasSkeletalRoleFileRequest(request.RoleProfile))
        {
            SkeletalRoleFileCookResult result;
            if (!CookSkeletalRoleFile(request, result, outError))
            {
                return false;
            }
            if (outSkeletal)
            {
                *outSkeletal = {.bDecodeAttempted = true, .DecodeStatus = 0,
                                .Report = result.Value.Cooked.Cook.DecodeReport};
            }
            return true;
        }
        auto options=Detail::MakeLegacyCookOptions(request);
        std::string error;
        if (!Detail::ValidateCookOptions(options, error))
        {
            outError = Core::Container::AnsiString(Core::Container::AnsiStringView(error.data(), error.size()));
            return false;
        }
        std::filesystem::path packagePath, manifestPath;
        if (!Detail::ValidateSingleCookOutputs(options.PackagePath, options.ManifestPath, packagePath, manifestPath, error))
        {
            outError = error;
            return false;
        }

        Core::Container::VariableArray<std::filesystem::path> inputs;
        if (!options.InputPath.empty())
        {
            inputs.push_back(options.InputPath);
        }
        else if (options.Kind == "texture")
        {
            for (const auto* path : options.OrmPaths())
            {
                if (!path->empty())
                {
                    inputs.push_back(*path);
                }
            }
        }
        using Core::Asset::AssetKind;
        const auto kind = options.Kind == "model" ? AssetKind::Model
                        : options.Kind == "environment" ? AssetKind::Environment
                                                        : AssetKind::World;
        if (!Detail::GuardSingleCookInputs(packagePath, manifestPath, kind, inputs, error))
        {
            outError = error;
            return false;
        }

        CookPreparedPlan guardedV1;
        const bool bV1 = options.Format == "nvmesh.v1.mesh3d.pnt.u32.clustered";
        if (bV1)
        {
            if (!PrepareCookOutputPlan(request, 1, nullptr, guardedV1, outError))
            {
                DiagnoseMissingModelLinkDirectory(request, outError);
                return false;
            }
            if (!ValidateCookOutputSet({&guardedV1, 1}, {}, outError))
            {
                return false;
            }
        }
        bool bSucceeded = false;
        if (options.Kind == "raw")
        {
            bSucceeded = CookRawAsset(options, error);
        }
        else if (options.Kind == "texture")
        {
            bSucceeded = CookTextureAsset(options, error);
        }
        else if (options.Kind == "model")
        {
            if (NorvesLib::Tools::AssetCook::IsSupportedSkeletalCookFormat(options.Format))
            {
                bSucceeded = CookSkeletalModelAsset(options, error, outSkeletal);
            }
            else
            {
                bSucceeded = CookModelAsset(options, error, outSkeletal, bV1 ? &guardedV1 : nullptr);
            }
        }
        else if (options.Kind == "material")
        {
            bSucceeded = CookFurMaterialAsset(options, error);
        }
        else if (options.Kind == "audio")
        {
            bSucceeded = CookAudioAsset(options, error, outDiagnostics ? &outDiagnostics->Audio : nullptr);
        }
        else if (options.Kind == "environment")
        {
            bSucceeded = CookEnvironmentAsset(options, packagePath, manifestPath, error);
        }
        else if (options.Kind == "video")
        {
            bSucceeded = CookVideoAsset(request, options, error);
        }
        else if (options.Kind == "world")
        {
            if (options.Format == Core::Asset::CookedGrassFieldFormatV0::ManifestFormat)
            {
                bSucceeded = CookGrassFieldAsset(options, error);
            }
            else if (options.Format == Core::Asset::CookedScatterFormatV0::ManifestFormat)
            {
                bSucceeded = CookScatterAsset(options, error);
            }
            else if (options.Format == Core::Asset::CookedMeshSequenceFormatV0::ManifestFormat)
            {
                bSucceeded = CookMeshSequenceAsset(options, packagePath, manifestPath, error);
            }
            else
            {
                bSucceeded = CookWorldAsset(options, error);
            }
        }
        outError = Core::Container::AnsiString(Core::Container::AnsiStringView(error.data(), error.size()));
        return bSucceeded;
    }
}
