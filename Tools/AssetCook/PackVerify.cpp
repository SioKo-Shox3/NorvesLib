#include "PackVerify.h"

#include "AssetCookOutput.h"
#include "NativeCookArguments.h"
#include "NativeCookPath.h"
#include "Asset/PackageIndex.h"
#include "Asset/PackageSource.h"
#include "Container/Map.h"
#include "Text/JsonDocument.h"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <system_error>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace Format = Core::Asset::AssetPackageFormatV1;
        using Core::Asset::FilePackageSource;
        using Core::Asset::PackageIndex;
        using Core::Asset::PackageIndexEntry;
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        using Core::Container::VariableArray;

        struct Reference
        {
            AnsiString Manifest;
            AnsiString Name;
            Core::Asset::AssetPackageFourCC Type;
            uint64_t Hash;
        };

        struct PathLess
        {
            bool operator()(const fs::path& left, const fs::path& right) const
            {
                return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
            }
        };

        // 参照元をパックごとにまとめ、索引は照合が終わったら手放す。
        using PackReferences = Core::Container::Map<fs::path, VariableArray<Reference>, PathLess>;

        AnsiString PathText(const fs::path& path)
        {
            AnsiString text;
            if (!Detail::EncodeCookPathUtf8(path, text))
            {
                return {};
            }
            return text;
        }

        void CollectFiles(const fs::path& root, PackReferences& packs, VariableArray<fs::path>& jsonFiles,
                          PackVerifyReport& report)
        {
            // フォルダを個別に列挙し、開けない場所があってもほかのフォルダを調べる。
            VariableArray<fs::path> pending{root};
            while (!pending.empty())
            {
                const auto dir = std::move(pending.back());
                pending.pop_back();
                std::error_code error;
                fs::directory_iterator it(dir, error);
                for (; !error && it != fs::directory_iterator(); it.increment(error))
                {
                    const auto& path = it->path();
                    std::error_code statusError;
                    const auto status = it->status(statusError);
                    if (fs::is_directory(status))
                    {
                        if (!it->is_symlink(statusError) && !statusError)
                        {
                            pending.push_back(path);
                        }
                    }
                    else if (fs::is_regular_file(status))
                    {
                        const auto extension = path.extension();
                        if (_wcsicmp(extension.c_str(), L".nvpkg") == 0)
                        {
                            packs.try_emplace(path.lexically_normal());
                        }
                        else if (_wcsicmp(extension.c_str(), L".json") == 0)
                        {
                            jsonFiles.push_back(path);
                        }
                    }
                    if (statusError)
                    {
                        report.Failures.push_back(PathText(path) + " のファイル情報を取得できません。");
                    }
                }
                if (error)
                {
                    report.Failures.push_back(PathText(dir) + " のファイルを列挙できません。");
                }
            }
            std::sort(report.Failures.begin(), report.Failures.end());
            std::sort(jsonFiles.begin(), jsonFiles.end());
        }

        // 根直下の配列を調べる。assets の名前が壊れていても、同じ要素にパックとハッシュの項目があれば目録とみなす。
        bool IsManifestCandidate(const Core::JsonValue& root)
        {
            for (size_t i = 0; i < root.GetObjectSize(); ++i)
            {
                const auto array = root.GetMemberValue(i);
                const bool bIsAssets = root.GetMemberName(i) == "assets";
                for (size_t j = 0; j < array.GetArraySize(); ++j)
                {
                    const auto element = array.GetArrayElement(j);
                    const bool bHasPackage = element.HasMember("cooked_package");
                    const bool bHasHash = element.HasMember("cooked_hash");
                    if (bIsAssets ? (bHasPackage || bHasHash || element.HasMember("cooked_version"))
                                  : (bHasPackage && bHasHash))
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        void CollectReferences(const fs::path& path, PackReferences& packs, PackVerifyReport& report)
        {
            const auto name = PathText(path);
            if (name.empty())
            {
                report.Failures.emplace_back("ファイルのパスを UTF-8 に変換できません。");
                return;
            }
            const auto source = FilePackageSource::Open(name);
            VariableArray<uint8_t> bytes;
            if (Core::Container::IsNull(source) || source->GetSize() > bytes.max_size())
            {
                report.Failures.push_back(name + " を開けないか、ファイルが大きすぎます。");
                return;
            }
            bytes.resize(static_cast<size_t>(source->GetSize()));
            if (!source->ReadRange(0, bytes.size(), bytes.data()))
            {
                report.Failures.push_back(name + " を読み込めません。");
                return;
            }
            const AnsiStringView text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            // 目録の判定時だけ UTF-8 の BOM を読み飛ばす。
            const bool bHasBom = bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF;
            auto jsonText = Detail::ToCoreString(bHasBom ? text.substr(3) : text);
            {
                Core::JsonDocument document;
                if (!Core::JsonDocument::TryParse(jsonText, document))
                {
                    report.Failures.push_back(name + " を JSON として解析できません。");
                    return;
                }
                if (!IsManifestCandidate(document.GetRoot()))
                {
                    return;
                }
            }

            ++report.ManifestCount;
            if (bHasBom)
            {
                jsonText = Detail::ToCoreString(text);
            }
            Core::Asset::AssetManifest manifest;
            if (!manifest.LoadFromJsonText(jsonText, name))
            {
                report.Failures.push_back(name + " をマニフェストとして解析できません。");
                return;
            }
            report.ReferenceCount += manifest.GetReferenceCount();
            for (size_t i = 0; i < manifest.GetReferenceCount(); ++i)
            {
                const auto& ref = manifest.GetReference(i);
                const auto pack = (path.parent_path() / ref.CookedPackage.c_str()).lexically_normal();
                packs[pack].push_back({name, ref.EntryName, ref.EntryType, ref.CookedHash});
            }
        }

        uint64_t ReadLe64(const uint8_t* data, size_t offset)
        {
            uint64_t value = 0;
            for (size_t i = 0; i < sizeof(value); ++i)
            {
                value |= static_cast<uint64_t>(data[offset + i]) << (8 * i);
            }
            return value;
        }

        bool CheckPadding(const uint8_t* bytes, size_t size, uint64_t offset, const AnsiString& name,
                          PackVerifyReport& report)
        {
            for (size_t i = 0; i < size; ++i)
            {
                if (bytes[i] != 0)
                {
                    char number[32];
                    std::snprintf(number, sizeof(number), "%llu", static_cast<unsigned long long>(offset + i));
                    report.Failures.push_back(name + " の埋め草が 0 ではありません（位置 " + number + "）。");
                    return false;
                }
            }
            return true;
        }

        bool ReadIndex(const FilePackageSource& source, const AnsiString& name, PackageIndex& index,
                       uint64_t& dataStart, PackVerifyReport& report)
        {
            VariableArray<uint8_t> prefix(Format::HeaderSize);
            if (!source.ReadRange(0, prefix.size(), prefix.data()))
            {
                report.Failures.push_back(name + " のヘッダを読み込めません。");
                return false;
            }
            namespace Header = Format::HeaderOffset;
            dataStart = PackageIndex::GetRequiredPrefixSize({prefix.data(), prefix.size()});
            if (dataStart == 0 || dataStart > source.GetSize() || dataStart > prefix.max_size())
            {
                report.Failures.push_back(name + " は NVPKG の版が未対応か、ヘッダまたは索引の大きさが不正です。");
                return false;
            }
            if (ReadLe64(prefix.data(), Header::PackageSize) != source.GetSize())
            {
                report.Failures.push_back(name + " のファイルサイズがヘッダの PackageSize と一致しません。");
                return false;
            }
            prefix.resize(static_cast<size_t>(dataStart));
            if (!source.ReadRange(Format::HeaderSize, prefix.size() - Format::HeaderSize,
                                  prefix.data() + Format::HeaderSize))
            {
                report.Failures.push_back(name + " の索引を読み込めません。");
                return false;
            }
            if (PackageIndex::Build({prefix.data(), prefix.size()}, source.GetSize(), index) !=
                Core::Asset::PackageIndexBuildStatus::Success)
            {
                report.Failures.push_back(name + " のエントリ表または名前表が不正です。");
                return false;
            }

            // Build が範囲と順序を確認した表の間には、埋め草だけが入る。
            const auto* data = prefix.data();
            const auto entries = ReadLe64(data, Header::EntryTableOffset);
            const auto names = ReadLe64(data, Header::NameTableOffset);
            const auto checkGap = [&](uint64_t begin, uint64_t end)
            {
                CheckPadding(data + begin, static_cast<size_t>(end - begin), begin, name, report);
            };
            checkGap(Format::HeaderSize, entries);
            checkGap(entries + ReadLe64(data, Header::EntryTableSize), names);
            checkGap(names + ReadLe64(data, Header::NameTableSize), dataStart);
            return true;
        }

        void VerifyContents(const Core::Container::TSharedPtr<FilePackageSource>& source, const AnsiString& name,
                            const PackageIndex& index, uint64_t cursor, VariableArray<uint8_t>& buffer,
                            PackVerifyReport& report)
        {
            VariableArray<const PackageIndexEntry*> entries;
            entries.reserve(index.GetEntryCount());
            for (size_t i = 0; i < index.GetEntryCount(); ++i)
            {
                entries.push_back(index.GetEntry(i));
            }
            std::stable_sort(entries.begin(), entries.end(), [](const auto* left, const auto* right)
            {
                return left->DataOffset < right->DataOffset;
            });

            const auto checkPadding = [&](uint64_t end)
            {
                while (cursor < end)
                {
                    const auto size = static_cast<size_t>(std::min<uint64_t>(buffer.size(), end - cursor));
                    if (!source->ReadRange(cursor, size, buffer.data()))
                    {
                        report.Failures.push_back(name + " の埋め草を読み込めません。");
                        return;
                    }
                    if (!CheckPadding(buffer.data(), size, cursor, name, report))
                    {
                        return;
                    }
                    cursor += size;
                }
            };

            for (const auto* entry : entries)
            {
                const auto label = [&]()
                {
                    return name + " のエントリ「" + entry->Name + "」";
                };
                if (entry->StoredSize != 0)
                {
                    if (entry->DataOffset < cursor)
                    {
                        report.Failures.push_back(label() + "がほかのエントリと重なっています。");
                    }
                    checkPadding(entry->DataOffset);
                    cursor = std::max(cursor, entry->DataOffset + entry->StoredSize);
                }

                uint64_t hash = entry->StoredSize == 0 ? Format::ZeroSizePayloadHash : Format::Fnv1a64OffsetBasis;
                uint64_t read = 0;
                while (read < entry->StoredSize)
                {
                    const auto size = static_cast<size_t>(std::min<uint64_t>(buffer.size(), entry->StoredSize - read));
                    if (!source->ReadRange(entry->DataOffset + read, size, buffer.data()))
                    {
                        report.Failures.push_back(label() + "を読み込めません。");
                        break;
                    }
                    for (size_t i = 0; i < size; ++i)
                    {
                        hash = (hash ^ buffer[i]) * Format::Fnv1a64Prime;
                    }
                    read += size;
                }
                if (read != entry->StoredSize)
                {
                    continue;
                }
                if (hash != entry->PayloadHash)
                {
                    report.Failures.push_back(label() + "のハッシュが索引の PayloadHash と一致しません。");
                    continue;
                }
                if (entry->Compression == Core::Asset::AssetPackageCompression::None)
                {
                    continue;
                }

                const auto entrySource = Core::Asset::PackageEntrySource::Open(source, entry->GetLocation());
                if (Core::Container::IsNull(entrySource))
                {
                    report.Failures.push_back(label() + "の圧縮の表が不正です。");
                    continue;
                }
                uint64_t offset = 0;
                while (offset < entry->UncompressedSize)
                {
                    const auto size = static_cast<size_t>(
                        std::min<uint64_t>(buffer.size(), entry->UncompressedSize - offset));
                    if (!entrySource->ReadRange(offset, size, buffer.data()))
                    {
                        char number[32];
                        std::snprintf(number, sizeof(number), "%llu", static_cast<unsigned long long>(offset));
                        report.Failures.push_back(label() + "を展開できません（展開後の位置 " + number + "）。");
                        break;
                    }
                    offset += size;
                }
            }
            checkPadding(source->GetSize());
        }

        void VerifyPack(const fs::path& path, const VariableArray<Reference>& references,
                        VariableArray<uint8_t>& buffer, PackVerifyReport& report)
        {
            const auto name = PathText(path);
            if (name.empty())
            {
                report.Failures.emplace_back("ファイルのパスを UTF-8 に変換できません。");
                return;
            }
            const auto source = FilePackageSource::Open(name);
            if (Core::Container::IsNull(source))
            {
                report.Failures.push_back(name + " がないか、パックを開けません。");
                return;
            }
            ++report.PackCount;
            if (references.empty())
            {
                report.Failures.push_back(name + " を参照するマニフェストがありません。");
            }
            PackageIndex index;
            uint64_t dataStart = 0;
            if (!ReadIndex(*source, name, index, dataStart, report))
            {
                return;
            }
            report.EntryCount += index.GetEntryCount();
            VerifyContents(source, name, index, dataStart, buffer, report);

            for (const auto& ref : references)
            {
                PackageIndexEntry entry;
                if (!index.Find(ref.Name, ref.Type, entry))
                {
                    report.Failures.push_back(ref.Manifest + " が参照するエントリ「" + ref.Name + "」（種別 " +
                                              Core::Asset::FormatAssetPackageFourCCText(ref.Type) + "）が " +
                                              name + " にありません。");
                }
                else if (entry.PayloadHash != ref.Hash)
                {
                    report.Failures.push_back(ref.Manifest + " の cooked_hash が " + name + " のエントリ「" +
                                              ref.Name + "」の PayloadHash と一致しません。");
                }
            }
        }
    } // namespace

    bool VerifyPackDirectory(const fs::path& dir, PackVerifyReport& report)
    {
        report = {};
        std::error_code error;
        if (!fs::is_directory(dir, error))
        {
            report.Failures.push_back(PathText(dir) + " がないか、フォルダを開けません。");
            return false;
        }

        PackReferences packs;
        VariableArray<fs::path> jsonFiles;
        CollectFiles(dir.lexically_normal(), packs, jsonFiles, report);
        for (const auto& path : jsonFiles)
        {
            CollectReferences(path, packs, report);
        }

        // どのチャンクサイズでも読み取りの境界がチャンクの途中に来ないようにする。
        VariableArray<uint8_t> buffer(Core::Asset::AssetPackageZstdFormat::MaximumChunkSize);
        for (const auto& [path, references] : packs)
        {
            VerifyPack(path, references, buffer, report);
        }
        if (report.PackCount == 0)
        {
            report.Failures.push_back(PathText(dir) + " に読み込めるパックがありません。");
        }
        if (report.ManifestCount == 0)
        {
            report.Failures.push_back(PathText(dir) + " にマニフェストがありません。");
        }
        if (report.ReferenceCount == 0)
        {
            report.Failures.push_back(PathText(dir) + " のマニフェストにパックへの参照がありません。");
        }
        return report.Failures.empty();
    }

    bool RunPackVerifyCommand(int argc, const char* const* argv, int& exitCode)
    {
        if (argc < 2 || !argv || !argv[1])
        {
            return false;
        }
        const AnsiStringView option(argv[1]);
        const auto separator = option.find('=');
        if (option.substr(0, separator) != AnsiStringView("--verify-pack"))
        {
            return false;
        }

        PackVerifyReport report;
        VariableArray<AnsiString> arguments;
        AnsiString error;
        const bool bSeparate = separator == AnsiStringView::npos;
        bool bPassed = false;
        if (!Detail::CollectNativeCookArguments(argc, argv, arguments, error) ||
            arguments.size() != (bSeparate ? 3u : 2u) ||
            (bSeparate ? arguments[2].empty() : arguments[1].size() <= separator + 1))
        {
            report.Failures.emplace_back("--verify-pack には配布フォルダを 1 つ指定してください。");
        }
        else
        {
            const auto value = bSeparate ? AnsiStringView(arguments[2])
                                         : AnsiStringView(arguments[1]).substr(separator + 1);
            bPassed = VerifyPackDirectory(fs::u8path(value.begin(), value.end()), report);
        }

        for (auto& failure : report.Failures)
        {
            std::replace(failure.begin(), failure.end(), '\r', ' ');
            std::replace(failure.begin(), failure.end(), '\n', ' ');
            std::fprintf(stderr, "AssetCook error: %s\n", failure.c_str());
        }
        std::fprintf(stdout, "PACK_VERIFY result=%s packs=%zu entries=%zu manifests=%zu references=%zu failures=%zu\n",
                     bPassed ? "ok" : "failed", report.PackCount, report.EntryCount, report.ManifestCount,
                     report.ReferenceCount, report.Failures.size());
        exitCode = bPassed ? 0 : 1;
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
