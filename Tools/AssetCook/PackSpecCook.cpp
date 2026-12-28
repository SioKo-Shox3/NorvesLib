#include "PackSpecCook.h"
#include "PackSpec.h"
#include "PackWriter.h"
#include "AssetCookLegacyOptions.h"
#include "AssetCookOutput.h"
#include "CookManagedStoreIndex.h"
#include "CookManagedStoreNative.h"
#include "ImportCliOptions.h"
#include "NativeCookArguments.h"
#include "NativeCookPath.h"
#include "ProvenanceSidecar.h"
#include "TextureAssetSetCook.h"
#include "Asset/PackageSource.h"
#include "Container/Map.h"
#include <cstdio>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace Paths = Detail::CookOutputPaths;
        using Core::Asset::AssetCookedReference;
        using Core::Asset::AssetPackageCompression;
        using Core::Container::VariableArray;
        using Text = Core::Container::AnsiString;
        using View = Core::Container::AnsiStringView;

        Text Describe(const fs::path& path)
        {
            Text result;
            if (!Detail::EncodeCookPathUtf8(path, result))
            {
                return "（パスを表示できません）";
            }
            return result;
        }

        struct Options
        {
            fs::path Spec, Source, Runtime, Manifest;
        };

        bool ParseOptions(const VariableArray<Text>& args, Options& options, Text& error)
        {
            const char* names[] = {"--pack-spec", "--source-root", "--runtime-root", "--manifest"};
            fs::path* targets[] = {&options.Spec, &options.Source, &options.Runtime, &options.Manifest};
            const auto cwd = fs::current_path();
            for (size_t i = 1; i < args.size(); ++i)
            {
                const View arg(args[i]);
                const auto separator = arg.find('=');
                const auto name = arg.substr(0, separator);
                size_t n = 0;
                while (n < std::size(names) && name != View(names[n]))
                {
                    ++n;
                }
                if (n == std::size(names))
                {
                    error = "使えない引数です。 " + args[i];
                    return false;
                }
                if (!targets[n]->empty())
                {
                    error = Text(names[n]) + " が重複しています。";
                    return false;
                }
                View value;
                if (separator != View::npos)
                {
                    value = arg.substr(separator + 1);
                }
                else if (i + 1 < args.size())
                {
                    value = View(args[++i]);
                }
                if (value.empty() || value.substr(0, 2) == View("--") ||
                    !Detail::ResolveTextureCliPath(fs::u8path(value.begin(), value.end()), cwd, *targets[n],
                                                   error, n == 1 || n == 2))
                {
                    error = Text(names[n]) + " に有効なパスを指定してください。";
                    return false;
                }
            }
            if (options.Spec.empty() || options.Runtime.empty())
            {
                error = "--pack-spec と --runtime-root が必要です。";
                return false;
            }
            if (options.Source.empty())
            {
                options.Source = cwd;
            }
            if (!fs::is_directory(options.Source))
            {
                error = "--source-root のフォルダがありません。";
                return false;
            }
            if (options.Manifest.empty())
            {
                options.Manifest = options.Runtime / "manifest.json";
            }
            if (!Paths::SamePath(options.Manifest.extension(), ".json"))
            {
                error = "--manifest には拡張子が .json のファイル名を指定してください。";
                return false;
            }
            if (!Paths::SamePath(options.Manifest.parent_path(), options.Runtime))
            {
                error = "--manifest は --runtime-root の直下に指定してください。";
                return false;
            }
            return true;
        }

        // 管理対象のフォルダとその配下、管理情報そのものへの書き込みを防ぐ。
        bool CheckWorkspace(const fs::path& directory, Core::Container::Set<fs::path>& checked, Text& error)
        {
            namespace Store = Detail::ManagedStoreNative;
            namespace Json = Detail::ManagedStoreJson;
            for (auto dir = directory; dir.has_filename(); dir = dir.parent_path())
            {
                if (!checked.insert(dir).second)
                {
                    break;
                }
                if (Paths::SamePath(dir.filename(), Store::StoreLeaf))
                {
                    error = "--asset-set の管理フォルダには出力できません。";
                    return false;
                }
                const auto store = dir.parent_path() / Store::StoreLeaf;
                if (!fs::exists(store))
                {
                    continue;
                }
                VariableArray<uint8_t> bytes;
                Core::JsonDocument header;
                Text id;
                CookManagedStoreIndex index;
                std::string reason;
                if (fs::exists(store / "pending") ||
                    !Detail::ReadSkeletalBinaryFile(store / "header.json", bytes, reason) ||
                    !Json::Json(bytes, header) || !Json::Hex(header.GetRoot().FindMember("store_id"), 32, id) ||
                    !Detail::ReadSkeletalBinaryFile(store / "roots.json", bytes, reason) ||
                    !ParseCookManagedStoreIndex(bytes, id, MaximumCookStoreRoots, index, error))
                {
                    error = "--asset-set の管理情報が更新中か、読み取れません。 " + Describe(store);
                    return false;
                }
                for (const auto& claim : index.Roots)
                {
                    const auto managed = dir.parent_path() / claim.RootLeaf.c_str();
                    if (Paths::SamePath(dir, managed) ||
                        (fs::exists(dir) && fs::exists(managed) && fs::equivalent(dir, managed)))
                    {
                        error = "--asset-set の管理対象には出力できません。 " + Describe(dir);
                        return false;
                    }
                }
            }
            return true;
        }

        struct Output
        {
            fs::path Target, Temporary;
            uint64_t Size = 0;
            VariableArray<Core::Asset::AssetPackageEntryLocation> Locations;

            bool Stage(Text& error)
            {
                const auto parent = Target.parent_path();
                fs::create_directories(parent);
                wchar_t path[MAX_PATH];
                if (!GetTempFileNameW(parent.c_str(), L"nvp", 0, path))
                {
                    error = "一時ファイルを作成できません。 " + Describe(parent);
                    return false;
                }
                Temporary = path;
                return true;
            }
        };

        bool ValidOutput(const fs::path& target)
        {
            for (auto path = target; path.has_filename(); path = path.parent_path())
            {
                const auto flags = GetFileAttributesW(path.c_str());
                if (flags == INVALID_FILE_ATTRIBUTES)
                {
                    const auto code = GetLastError();
                    if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)
                    {
                        return false;
                    }
                    continue;
                }
                const bool bDirectory = (flags & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const bool bExpectedDirectory = path != target;
                if ((flags & FILE_ATTRIBUTE_REPARSE_POINT) || bDirectory != bExpectedDirectory)
                {
                    return false;
                }
            }
            return true;
        }

        struct PathLess
        {
            bool operator()(const fs::path& a, const fs::path& b) const
            {
                return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
            }
        };

        // ファイル名が異なるハードリンクも、ボリュームとファイル番号で照合する。
        struct FileId
        {
            DWORD Volume, High, Low;
            auto operator<=>(const FileId&) const = default;
        };

        bool ReadFileId(const fs::path& path, FileId& id, Text& error)
        {
            Detail::ManagedStoreNative::Handle file;
            file.Value = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            BY_HANDLE_FILE_INFORMATION info{};
            if (file.Value == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file.Value, &info))
            {
                error = "ファイルの識別情報を取得できません。 " + Describe(path);
                return false;
            }
            id = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
            return true;
        }

        struct Outputs
        {
            // パックの宣言順に並べ、末尾をマニフェストにする。
            VariableArray<Output> Files;
            Core::Container::Set<fs::path, PathLess> Targets;
            Core::Container::Set<FileId> Existing;

            ~Outputs()
            {
                for (const auto& output : Files)
                {
                    if (!output.Temporary.empty() && !DeleteFileW(output.Temporary.c_str()))
                    {
                        std::fprintf(stderr, "警告 一時ファイルを削除できません。 %s\n", Describe(output.Temporary).c_str());
                    }
                }
            }

            bool CheckInput(const fs::path& input, Text& error) const
            {
                bool bOverlap = Targets.contains(input.lexically_normal());
                if (!bOverlap && !Existing.empty() && fs::exists(input))
                {
                    FileId id;
                    if (!ReadFileId(input, id, error))
                    {
                        return false;
                    }
                    bOverlap = Existing.contains(id);
                }
                if (bOverlap)
                {
                    error = "出力先が入力ファイルと重なります。 " + Describe(input);
                    return false;
                }
                return true;
            }

            bool Prepare(const Options& options, const PackSpec& spec, Text& error)
            {
                for (const auto& pack : spec.Packs)
                {
                    Files.emplace_back().Target = pack.Assets.front().Request.PackagePath.lexically_normal();
                }
                Files.emplace_back().Target = options.Manifest;
                for (const auto& file : Files)
                {
                    const auto& target = file.Target;
                    if (!ValidOutput(target))
                    {
                        error = "出力先にリンクがあるか、ファイルとフォルダの指定が重なります。 " + Describe(target);
                        return false;
                    }
                    bool bUnique = Targets.insert(target).second;
                    if (fs::exists(target))
                    {
                        FileId id;
                        if (!ReadFileId(target, id, error))
                        {
                            return false;
                        }
                        bUnique &= Existing.insert(id).second;
                    }
                    if (!bUnique)
                    {
                        error = "出力先が重なります。 " + Describe(target);
                        return false;
                    }
                }
                for (const auto& file : Files)
                {
                    for (auto dir = file.Target.parent_path(); dir.has_filename(); dir = dir.parent_path())
                    {
                        if (Targets.contains(dir))
                        {
                            error = "出力ファイルと出力フォルダが重なります。 " + Describe(dir);
                            return false;
                        }
                    }
                }
                return CheckInput(options.Spec, error);
            }

            bool Publish(Text& error)
            {
                for (auto& output : Files)
                {
                    if (!MoveFileExW(output.Temporary.c_str(), output.Target.c_str(), MOVEFILE_REPLACE_EXISTING))
                    {
                        error = "出力ファイルを置き換えられません。 " + Describe(output.Target);
                        return false;
                    }
                    output.Temporary.clear();
                }
                return true;
            }
        };

        // 既に書いたパックは、重複した資産の範囲だけを読み戻して比較する。
        bool Matches(const Output& file, size_t entry, const VariableArray<uint8_t>& bytes)
        {
            const auto source = Core::Asset::FilePackageSource::Open(Describe(file.Temporary));
            const auto input = Core::Asset::PackageEntrySource::Open(source, file.Locations[entry]);
            if (Core::Container::IsNull(input) || input->GetSize() != bytes.size())
            {
                return false;
            }
            VariableArray<uint8_t> buffer(std::min<size_t>(Core::Asset::AssetPackageZstdFormat::DefaultChunkSize, bytes.size()));
            for (size_t offset = 0; offset < bytes.size();)
            {
                const auto count = std::min(buffer.size(), bytes.size() - offset);
                if (!input->ReadRange(offset, count, buffer.data()) ||
                    std::memcmp(buffer.data(), bytes.data() + offset, count) != 0)
                {
                    return false;
                }
                offset += count;
            }
            return true;
        }

        struct PackPayload
        {
            CookedAssetPayload Asset;
            PackCompression Compression;
        };

        struct GeneratedAsset
        {
            size_t Pack, Entry, Size;
            Text Format;
        };

        struct PackCook
        {
            PackSpec Spec;
            Outputs Destinations;
            VariableArray<AssetCookedReference> References;
            VariableArray<uint64_t> UncompressedHashes; // References と同じ順で自己検査に使う。
            Core::Container::Map<Text, GeneratedAsset> Generated;

            bool AddGenerated(size_t packIndex, PackAsset& asset, size_t imageIndex, CookedAssetPayload& item,
                              VariableArray<PackPayload>& payloads, Text& error)
            {
                auto& ref = item.Reference;
                const auto key = PackAssetKey(ref.LogicalPath, Core::Asset::GetAssetKindName(ref.Kind), ref.Variant);
                const bool bExplicit = Spec.AssetKeys.contains(key);
                auto previous = Generated.find(key);
                if (bExplicit || previous != Generated.end())
                {
                    if (!bExplicit)
                    {
                        const auto& first = previous->second;
                        if (ref.Format != first.Format || item.Bytes.size() != first.Size ||
                            !(first.Pack == packIndex ? payloads[first.Entry].Asset.Bytes == item.Bytes
                                                     : Matches(Destinations.Files[first.Pack], first.Entry, item.Bytes)))
                        {
                            error = asset.Location + " 同じ資産の形式または内容が一致しません。 " + ref.LogicalPath;
                            return false;
                        }
                    }
                    std::fprintf(stdout, "%s %s %s\n", asset.Location.c_str(), ref.LogicalPath.c_str(),
                                 bExplicit ? "spec の指定を使い、モデルからの出力を省きました。"
                                           : "最初の出力と同じため、重複分を省きました。");
                    return true;
                }
                ref.EntryName = asset.Request.EntryName;
                if (ref.Kind == Core::Asset::AssetKind::Texture)
                {
                    char suffix[48];
                    std::snprintf(suffix, sizeof(suffix), ".img%zu.nvtex", imageIndex);
                    ref.EntryName += suffix;
                }
                else
                {
                    ref.EntryName += ".collision";
                }
                if (!Spec.Packs[packIndex].EntryKeys.insert(ref.EntryName + "\n" + ref.EntryTypeText).second)
                {
                    error = asset.Location + ".entry_name モデルから生成した名前が重複しています。 " + ref.EntryName;
                    return false;
                }
                Generated.emplace(key, GeneratedAsset{packIndex, payloads.size(), item.Bytes.size(), ref.Format});
                // この行から実際に書き出す名前だけを取り除く。
                auto compression = PackCompression::Default;
                const auto found = asset.GeneratedCompression.find(ref.EntryName);
                if (found != asset.GeneratedCompression.end())
                {
                    compression = found->second;
                    asset.GeneratedCompression.erase(found);
                }
                payloads.push_back({std::move(item), compression});
                return true;
            }

            bool CookPack(size_t index, Text& error)
            {
                auto& pack = Spec.Packs[index];
                VariableArray<PackPayload> payloads;
                for (auto& asset : pack.Assets)
                {
                    auto request = asset.Request;
                    const auto options = Detail::MakeLegacyCookOptions(request);
                    if (!PrepareSingleCookProvenance(options.PrimaryInputPath(), request.LogicalPath,
                                                     ProvenanceCliOptions{}, request.Provenance, error))
                    {
                        error = asset.Location + " 生成元の記録を読み込めません。 " + request.LogicalPath + " " + error;
                        return false;
                    }
                    // 記録がなくても、次の cook で出力を記録として読まないようにする。
                    if (!Destinations.CheckInput(request.Provenance.FilePath, error))
                    {
                        error = asset.Location + " " + request.LogicalPath + " " + error;
                        return false;
                    }
                    AssetPayloadCookResult result;
                    if (!CookAssetPayloads(request, result, error) || result.Payloads.empty())
                    {
                        error = asset.Location + " 資産を焼けません。 " + request.LogicalPath + " " + error;
                        return false;
                    }
                    for (const auto& input : result.InputFiles)
                    {
                        if (!Destinations.CheckInput(input, error))
                        {
                            error = asset.Location + " " + error;
                            return false;
                        }
                    }
                    payloads.push_back({std::move(result.Payloads.front()), asset.Compression});
                    for (size_t i = 1; i < result.Payloads.size(); ++i)
                    {
                        if (!AddGenerated(index, asset, i - 1, result.Payloads[i], payloads, error))
                        {
                            return false;
                        }
                    }
                    if (!asset.GeneratedCompression.empty())
                    {
                        error = asset.Location + ".generated_compression." + asset.GeneratedCompression.begin()->first +
                                " このモデルから書き出すエントリ名を指定してください。";
                        return false;
                    }
                }
                VariableArray<PackWriterEntry> entries;
                for (const auto& [item, compression] : payloads)
                {
                    entries.push_back({item.Reference.EntryName, item.Reference.EntryType, item.Bytes, compression});
                }
                PackLayout layout;
                auto& output = Destinations.Files[index];
                if (!BuildPackLayout(entries, PackAlignment, layout, error) || !output.Stage(error) ||
                    !WritePackFile(output.Temporary, entries, layout, error))
                {
                    error = pack.RelativePath + " " + error;
                    return false;
                }
                output.Size = layout.PackageSize;
                output.Locations = std::move(layout.Locations);
                for (size_t i = 0; i < payloads.size(); ++i)
                {
                    auto& ref = payloads[i].Asset.Reference;
                    ref.CookedPackage = pack.RelativePath;
                    ref.CookedHash = layout.PayloadHashes[i];
                    ref.CookedHashHex = Core::Asset::FormatAssetHashHex(ref.CookedHash);
                    const auto& entry = entries[i];
                    UncompressedHashes.push_back(output.Locations[i].Compression == AssetPackageCompression::None
                        ? ref.CookedHash : Core::Asset::ComputeAssetPackagePayloadHash(entry.Payload.data(), entry.Payload.size()));
                    References.push_back(std::move(ref));
                }
                return true;
            }

            bool Verify(const Options& options, Text& error) const
            {
                std::string reason;
                VariableArray<uint8_t> bytes;
                Core::Asset::AssetSystem system(Describe(options.Runtime));
                if (!Detail::ReadSkeletalBinaryFile(options.Manifest, bytes, reason) ||
                    !system.LoadManifestFromJsonText(
                        Detail::ToCoreString(View(reinterpret_cast<const char*>(bytes.data()), bytes.size())),
                        Describe(options.Manifest)) || system.GetAssetCount() != References.size())
                {
                    error = "書き出したマニフェストを読み取れないか、参照数が一致しません。";
                    return false;
                }
                for (size_t i = 0; i < References.size(); ++i)
                {
                    const auto& ref = References[i];
                    const auto result = system.ResolveAsset(ref.LogicalPath, ref.Kind, ref.Variant);
                    if (result.Status != Core::Asset::AssetResolveStatus::SuccessCooked || !result.UsedCooked() ||
                        Core::Asset::ComputeAssetPackagePayloadHash(result.Blob.GetData(), result.Blob.GetSize()) != UncompressedHashes[i])
                    {
                        error = "焼いた資産を読み込めないか、ハッシュが一致しません。 " + ref.LogicalPath;
                        return false;
                    }
                }
                return true;
            }

            void WarnUnused(const fs::path& runtime) const
            {
                for (const char* unit : PackUnits)
                {
                    const auto dir = runtime / unit;
                    if (!fs::is_directory(dir))
                    {
                        continue;
                    }
                    for (const auto& item : fs::recursive_directory_iterator(dir))
                    {
                        if (!Paths::SamePath(item.path().extension(), ".nvpkg") || !item.is_regular_file())
                        {
                            continue;
                        }
                        if (!Destinations.Targets.contains(item.path().lexically_normal()))
                        {
                            std::fprintf(stderr, "警告 マニフェストから参照されないパックが残っています。 %s\n",
                                         Describe(item.path()).c_str());
                        }
                    }
                }
            }

            bool Run(const Options& options, Text& error)
            {
                Core::Container::Set<fs::path> checked;
                if (!CheckWorkspace(options.Runtime, checked, error) ||
                    !ReadPackSpec(options.Spec, options.Source, options.Manifest, Spec, error) ||
                    !Destinations.Prepare(options, Spec, error))
                {
                    return false;
                }
                for (const auto& file : Destinations.Files)
                {
                    if (!CheckWorkspace(file.Target.parent_path(), checked, error))
                    {
                        return false;
                    }
                }
                for (size_t i = 0; i < Spec.Packs.size(); ++i)
                {
                    if (!CookPack(i, error))
                    {
                        return false;
                    }
                }
                auto& manifest = Destinations.Files.back();
                std::string reason;
                Text json;
                if (!Detail::SerializeCookedManifestReferences(References, json, reason) ||
                    !manifest.Stage(error) || !Detail::WriteSkeletalTextFile(manifest.Temporary, json, reason))
                {
                    error = Text("マニフェストを書き出せません。 ") + reason.c_str() + error;
                    return false;
                }
                {
                    Core::Asset::AssetManifest parsed;
                    if (!parsed.LoadFromJsonText(Detail::ToCoreString(View(json))) ||
                        parsed.GetReferenceCount() != References.size())
                    {
                        error = parsed.GetParseStatus() == Core::Asset::AssetManifestParseStatus::DuplicateAsset
                                    ? "論理パス・種別・variant を「|」でつなぐと同じ名前になる資産があります。"
                                    : "生成したマニフェストを読み取れないか、参照数が一致しません。";
                        return false;
                    }
                }
                if (!Destinations.Publish(error) || !Verify(options, error))
                {
                    return false;
                }
                WarnUnused(options.Runtime);
                for (size_t i = 0; i < Spec.Packs.size(); ++i)
                {
                    const auto& pack = Spec.Packs[i];
                    const auto& file = Destinations.Files[i];
                    size_t compressed = 0;
                    uint64_t payloadBytes = 0;
                    for (const auto& location : file.Locations)
                    {
                        compressed += location.Compression == AssetPackageCompression::Zstd;
                        payloadBytes += location.UncompressedSize;
                    }
                    std::fprintf(stdout, "PACK_COOK pack=%s/%s entries=%zu bytes=%llu compressed=%zu payload_bytes=%llu\n",
                                 pack.Unit.c_str(), pack.Name.c_str(), file.Locations.size(),
                                 static_cast<unsigned long long>(file.Size), compressed, static_cast<unsigned long long>(payloadBytes));
                }
                std::fprintf(stdout, "PACK_COOK_DONE packs=%zu references=%zu manifest=%s\n", Spec.Packs.size(),
                             References.size(), Describe(options.Manifest).c_str());
                return true;
            }
        };
    } // namespace

    bool RunPackSpecCommand(int argc, const char* const* argv, int& exitCode)
    {
        bool bFound = false;
        for (int i = 1; i < argc; ++i)
        {
            const View arg(argv[i]);
            bFound |= arg.substr(0, arg.find('=')) == View("--pack-spec");
        }
        if (!bFound)
        {
            return false;
        }
        Text error;
        exitCode = 1;
        try
        {
            VariableArray<Text> args;
            Options options;
            if (!Detail::CollectNativeCookArguments(argc, argv, args, error))
            {
                error = "引数を UTF-8 に変換できません。";
            }
            else if (ParseOptions(args, options, error) && PackCook{}.Run(options, error))
            {
                exitCode = 0;
                return true;
            }
        }
        catch (const fs::filesystem_error& exception)
        {
            error = "ファイルまたはフォルダを操作できません。 " + Describe(exception.path1());
        }
        catch (...)
        {
            error = "パックの作成中にエラーが発生しました。";
        }
        std::fprintf(stderr, "AssetCook error: %s\n", error.c_str());
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
