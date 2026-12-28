// 合成したマニフェストと NVPKG v1 を使い、登録・解決・読み込み・起動の時間を測る。
#include "Asset/AssetSystem.h"
#include "Asset/PackageIndex.h"
#include "Debug/Stats.h"
#include "Diagnostics/BuildInfo.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <utility>

#if NORVES_ENABLE_STATS
namespace
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::Asset;
    using Container::String;
    using Container::VariableArray;
    using NorvesLib::Debug::FrameTimeline;
    using References = VariableArray<AssetCookedReference>;
    constexpr const char* ManifestName = "benchmark-manifest.json";

    struct Options
    {
        uint32_t Assets = 2000;
        uint32_t Packs = 200;
        uint32_t ManifestRefs = 10000;
        uint32_t Repeat = 3;
        String Out;
        String WorkDir;
    };

    bool ParseCount(const String& text, uint32_t& count)
    {
        if (text.empty())
        {
            return true;
        }
        const char* end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, count);
        return result.ec == std::errc{} && result.ptr == end && count > 0;
    }

    bool ParseArguments(int argc, wchar_t** argv, Options& options)
    {
        String assets, packs, refs, repeat;
        struct Argument
        {
            const wchar_t* Key;
            String& Value;
        };
        Argument arguments[] = {
            {L"--assets", assets}, {L"--packs", packs}, {L"--manifest-refs", refs},
            {L"--repeat", repeat}, {L"--out", options.Out}, {L"--work-dir", options.WorkDir}};

        for (int i = 1; i < argc; i += 2)
        {
            auto* argument = std::find_if(std::begin(arguments), std::end(arguments), [&](const Argument& item)
            {
                return std::wcscmp(item.Key, argv[i]) == 0;
            });
            if (argument == std::end(arguments) || !argument->Value.empty() || i + 1 == argc)
            {
                return false;
            }
            const wchar_t* value = argv[i + 1];
            if (!*value || std::wcsncmp(value, L"--", 2) == 0 ||
                !Platform::WideToUtf8(value, std::wcslen(value), argument->Value))
            {
                return false;
            }
        }
        return !options.Out.empty() && !options.WorkDir.empty() &&
               ParseCount(assets, options.Assets) && ParseCount(packs, options.Packs) &&
               ParseCount(refs, options.ManifestRefs) && ParseCount(repeat, options.Repeat) &&
               options.Packs <= options.Assets;
    }

    void Require(bool success, const char* message)
    {
        if (!success)
        {
            throw message;
        }
    }

    struct Timer
    {
        int64_t Start = FrameTimeline::NowTicks();

        double ElapsedMs() const
        {
            return (FrameTimeline::NowTicks() - Start) * 1000.0 / FrameTimeline::TicksPerSecond();
        }
    };

    double Median(VariableArray<double>& values)
    {
        std::sort(values.begin(), values.end());
        const size_t mid = values.size() / 2;
        return values.size() % 2 ? values[mid] : (values[mid - 1] + values[mid]) * 0.5;
    }

    AssetBlob::ByteSpan AsBytes(const String& text)
    {
        return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
    }

    // 新規作成できたファイルだけを記録し、途中で失敗したときも片付ける。
    struct WorkFiles
    {
        VariableArray<String> Paths;

        void Write(String path, AssetBlob::ByteSpan bytes)
        {
            auto& ops = Platform::GetDefaultFileOperations();
            Platform::IFileOperations::Handle file = nullptr;
            Container::WideString native;
            if (Platform::ToNativePath(path, native) != 0 || ops.CreateNew(native, file) != 0)
            {
                std::fprintf(stderr, "作業ファイル「%s」を新規作成できません。\n", path.c_str());
                throw "作業フォルダの権限や同名のファイルがないか確認してください。";
            }
            // 生成前に全ファイル分を確保してあるため、記録のための再確保は起きない。
            Paths.push_back(std::move(path));
            const auto error = ops.Write(file, bytes);
            Require(ops.Close(file) == 0 && error == 0, "作業ファイルを書き込めません。");
        }

        bool Cleanup()
        {
            bool success = true;
            for (const String& path : Paths)
            {
                if (!Platform::DeleteFileIfExists(path).bSuccess)
                {
                    std::fprintf(stderr, "作業ファイル「%s」を削除できません。\n", path.c_str());
                    success = false;
                }
            }
            Paths.clear();
            return success;
        }

        ~WorkFiles() { Cleanup(); }
    };

    struct Pack
    {
        AssetBlob::ByteArray Bytes;
        PackageIndex Index;
    };

    struct DataSet
    {
        String Root;
        References Refs;
        VariableArray<Pack> Packs;
        String ManifestText;
        String ExtraText;
        uint64_t PayloadBytes = 0;
        uint64_t PackageBytes = 0;
    };

    String NumberedName(const char* pattern, uint32_t id)
    {
        char name[64];
        std::snprintf(name, sizeof(name), pattern, id);
        return name;
    }

    uint32_t NextRandom(uint32_t& state)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    template<typename T>
    void Store(uint8_t* dest, size_t offset, T value)
    {
        static_assert(std::endian::native == std::endian::little);
        std::memcpy(dest + offset, &value, sizeof(value));
    }

    void MakePack(DataSet& data, WorkFiles& files, uint32_t count, uint32_t& seed)
    {
        using namespace AssetPackageFormatV1;
        constexpr AssetKind kinds[] = {AssetKind::Texture, AssetKind::Model, AssetKind::Audio};
        constexpr AssetPackageFourCC types[] = {MakeAssetPackageFourCC('T', 'E', 'X', '0'),
                                               MakeAssetPackageFourCC('M', 'D', 'L', '0'),
                                               MakeAssetPackageFourCC('A', 'U', 'D', '0')};
        const String name = NumberedName("benchmark-%08u.nvpkg", static_cast<uint32_t>(data.Packs.size()));
        const size_t first = data.Refs.size();
        const size_t tableSize = count * EntryRecordSize;
        const size_t names = HeaderSize + tableSize;
        size_t nameSize = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto id = static_cast<uint32_t>(first + i);
            auto& ref = data.Refs.emplace_back();
            ref.LogicalPath = NumberedName("synthetic/asset-%08u", id);
            ref.EntryName = NumberedName("entry-%08u", id);
            ref.Kind = kinds[id % std::size(kinds)];
            ref.EntryType = types[id % std::size(types)];
            ref.EntryTypeText = FormatAssetPackageFourCCText(ref.EntryType);
            ref.CookedPackage = name;
            ref.Variant = AssetManifest::DefaultVariant;
            ref.Format = "synthetic";
            ref.CookedVersion = 1;
            nameSize += ref.EntryName.size();
        }

        auto& pack = data.Packs.emplace_back();
        auto& bytes = pack.Bytes;
        const size_t payload = (names + nameSize + MinimumAlignment - 1) / MinimumAlignment * MinimumAlignment;
        bytes.resize(payload);
        size_t nameOffset = names;
        for (uint32_t i = 0; i < count; ++i)
        {
            auto& ref = data.Refs[first + i];
            const size_t offset = bytes.size();
            const size_t size = (8 + NextRandom(seed) % 57) * 1024;
            bytes.resize(offset + size);
            for (size_t j = 0; j < size; j += sizeof(uint32_t))
            {
                Store(bytes.data(), offset + j, NextRandom(seed));
            }
            data.PayloadBytes += size;
            ref.SourceHash = ref.CookedHash = ComputeAssetPackagePayloadHash(bytes.data() + offset, size);
            ref.SourceHashHex = ref.CookedHashHex = FormatAssetHashHex(ref.CookedHash);
            std::memcpy(bytes.data() + nameOffset, ref.EntryName.data(), ref.EntryName.size());
            uint8_t* record = bytes.data() + HeaderSize + i * EntryRecordSize;
            Store<uint64_t>(record, EntryOffset::NameOffset, nameOffset);
            Store<uint32_t>(record, EntryOffset::NameSize, static_cast<uint32_t>(ref.EntryName.size()));
            Store(record, EntryOffset::Type, ref.EntryType);
            Store(record, EntryOffset::Compression, AssetPackageCompression::None);
            Store<uint64_t>(record, EntryOffset::DataOffset, offset);
            Store<uint64_t>(record, EntryOffset::StoredSize, size);
            Store<uint64_t>(record, EntryOffset::UncompressedSize, size);
            Store(record, EntryOffset::PayloadHash, ref.CookedHash);
            nameOffset += ref.EntryName.size();
        }

        uint8_t* header = bytes.data();
        std::memcpy(header + HeaderOffset::Magic, Magic, MagicSize);
        Store<uint32_t>(header, HeaderOffset::HeaderSize, HeaderSize);
        Store(header, HeaderOffset::VersionMajor, VersionMajor);
        Store(header, HeaderOffset::VersionMinor, VersionMinor);
        Store(header, HeaderOffset::EndianMarker, EndianMarker);
        Store<uint32_t>(header, HeaderOffset::EntryRecordSize, EntryRecordSize);
        Store<uint64_t>(header, HeaderOffset::PackageSize, bytes.size());
        Store(header, HeaderOffset::EntryCount, count);
        Store<uint64_t>(header, HeaderOffset::EntryTableOffset, HeaderSize);
        Store<uint64_t>(header, HeaderOffset::EntryTableSize, tableSize);
        Store<uint64_t>(header, HeaderOffset::NameTableOffset, names);
        Store<uint64_t>(header, HeaderOffset::NameTableSize, nameSize);
        Store<uint64_t>(header, HeaderOffset::BlobDataOffset, payload);
        Store(header, HeaderOffset::Alignment, MinimumAlignment);
        Require(PackageIndex::Build({header, payload}, bytes.size(), pack.Index) == PackageIndexBuildStatus::Success &&
                pack.Index.GetEntryCount() == count, "作成したパックの索引を読み取れません。");
        data.PackageBytes += bytes.size();
        files.Write(Platform::JoinPath(data.Root, name), bytes);
    }

    String MakeManifest(const References& refs, uint32_t count)
    {
        JsonWriter json;
        json.BeginObject();
        json.WriteUInt64("version", 1);
        json.BeginArray("assets");
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& ref = refs[i];
            json.BeginObject();
            json.WriteString("logical_path", ref.LogicalPath);
            json.WriteString("kind", GetAssetKindName(ref.Kind));
            json.WriteString("source_hash", ref.SourceHashHex);
            json.WriteString("variant", ref.Variant);
            json.WriteString("format", ref.Format);
            json.WriteString("cooked_package", ref.CookedPackage);
            json.WriteString("entry_name", ref.EntryName);
            json.WriteString("entry_type", ref.EntryTypeText);
            json.WriteString("cooked_hash", ref.CookedHashHex);
            json.WriteUInt64("cooked_version", ref.CookedVersion);
            json.EndObject();
        }
        json.EndArray();
        json.EndObject();
        Require(json.IsComplete(), "マニフェストの JSON を作成できません。");
        return json.ToString();
    }

    void Generate(const Options& options, DataSet& data, WorkFiles& files)
    {
        Require(Platform::GetAbsolutePath(options.WorkDir, data.Root) == 0 &&
                Platform::CreateDirectories(data.Root).bSuccess, "作業フォルダを用意できません。");
        data.Refs.reserve((std::max)(options.Assets, options.ManifestRefs));
        data.Packs.reserve(options.Packs);
        files.Paths.reserve(static_cast<size_t>(options.Packs) + 2);
        uint32_t seed = 0x2a59b38du;
        for (uint32_t p = 0; p < options.Packs; ++p)
        {
            MakePack(data, files, options.Assets / options.Packs + (p < options.Assets % options.Packs), seed);
        }
        // 追加の参照は同じエントリに別の論理パスを割り当てる。
        for (uint32_t i = options.Assets; i < options.ManifestRefs; ++i)
        {
            data.Refs.push_back(data.Refs[i % options.Assets]);
            data.Refs.back().LogicalPath = NumberedName("synthetic/asset-%08u", i);
        }
        data.ManifestText = MakeManifest(data.Refs, options.Assets);
        data.ExtraText = MakeManifest(data.Refs, options.ManifestRefs);
        files.Write(Platform::JoinPath(data.Root, ManifestName), AsBytes(data.ManifestText));
        files.Write(Platform::JoinPath(data.Root, "benchmark-refs.json"), AsBytes(data.ExtraText));
        for (const String& path : files.Paths)
        {
            AssetBlob::ByteArray bytes;
            Require(Platform::ReadFileBytes(path, bytes).bSuccess, "計測前に作業ファイルを読み込めません。");
        }
    }

    bool SameReference(const AssetCookedReference& a, const AssetCookedReference& b)
    {
        return a.LogicalPath == b.LogicalPath && a.Kind == b.Kind && a.Variant == b.Variant &&
               a.Format == b.Format && a.CookedPackage == b.CookedPackage && a.EntryName == b.EntryName &&
               a.EntryType == b.EntryType && a.EntryTypeText == b.EntryTypeText &&
               a.SourceHash == b.SourceHash && a.SourceHashHex == b.SourceHashHex &&
               a.CookedHash == b.CookedHash && a.CookedHashHex == b.CookedHashHex &&
               a.CookedVersion == b.CookedVersion && a.bHasSkeletalMetadata == b.bHasSkeletalMetadata;
    }

    AssetManifest MeasureManifest(JsonWriter& json, const char* key, const String& text,
                                  const References& expected, uint32_t count, uint32_t repeat)
    {
        VariableArray<double> parse, load;
        AssetManifest manifest;
        for (uint32_t r = 0; r < repeat; ++r)
        {
            JsonDocument document;
            Timer parseTimer;
            const bool parsed = JsonDocument::TryParse(text, document);
            parse.push_back(parseTimer.ElapsedMs());
            Require(parsed && document.GetRoot().FindMember("assets").GetArraySize() == count,
                    "JSON の解析結果が生成した参照数と一致しません。");

            manifest.Reset();
            Timer loadTimer;
            const bool loaded = manifest.LoadFromJsonText(text);
            load.push_back(loadTimer.ElapsedMs());
            Require(loaded && manifest.GetReferenceCount() == count, "マニフェストを全件登録できません。");
            for (size_t i = 0; i < count; ++i)
            {
                Require(SameReference(expected[i], manifest.GetReference(i)),
                        "マニフェストに登録した参照が生成した内容と一致しません。");
            }
        }
        const auto stats = manifest.ComputeIndexStats();
        Require(stats.ReferenceCount == count, "索引とマニフェストの参照数が一致しません。");
        json.BeginObject(key);
        json.WriteNumber("json_parse_ms", Median(parse));
        json.WriteNumber("load_from_json_text_ms", Median(load));
        json.WriteUInt64("reference_count", stats.ReferenceCount);
        json.WriteUInt64("slot_count", stats.SlotCount);
        json.WriteUInt64("total_probes", stats.TotalProbes);
        json.WriteUInt64("max_probes", stats.MaxProbes);
        json.WriteNumber("average_probes", static_cast<double>(stats.TotalProbes) / stats.ReferenceCount);
        json.EndObject();
        return manifest;
    }

    String DuplicateKey(const AssetCookedReference& ref)
    {
        String key = ref.LogicalPath;
        key += "|";
        key += GetAssetKindName(ref.Kind);
        key += "|";
        key += ref.Variant;
        return key;
    }

    double RegisterLinear(const References& refs, const AssetManifest& manifest, References& registered)
    {
        const size_t count = manifest.GetReferenceCount();
        // 旧方式では追加のたびに、登録済みの全件について文字列のキーを作り直す。
        Timer timer;
        for (size_t i = 0; i < count; ++i)
        {
            const auto& ref = refs[i];
            const String key = DuplicateKey(ref);
            for (const auto& existing : registered)
            {
                Require(DuplicateKey(existing) != key, "旧方式の登録で参照の重複を検出しました。");
            }
            registered.push_back(ref);
        }
        const double elapsed = timer.ElapsedMs();
        for (size_t i = 0; i < registered.size(); ++i)
        {
            Require(SameReference(registered[i], manifest.GetReference(i)), "旧方式と新方式で登録結果が異なります。");
        }
        return elapsed;
    }

    AssetManifestResolveResult ResolveLinear(const References& refs, const AssetCookedReference& request)
    {
        const auto path = AssetPath::Normalize(request.LogicalPath);
        for (const auto& ref : refs)
        {
            if (ref.LogicalPath == path.GetLogicalPath() && ref.Kind == request.Kind && ref.Variant == request.Variant)
            {
                return {AssetManifestResolveStatus::CookedReferenceFound, ref};
            }
        }
        return {};
    }

    void MeasureResolve(JsonWriter& json, const References& refs, const AssetManifest& manifest, uint32_t repeat)
    {
        VariableArray<double> linear, indexed;
        for (uint32_t r = 0; r < repeat; ++r)
        {
            VariableArray<AssetManifestResolveResult> oldResults(refs.size()), newResults(refs.size());
            Timer oldTimer;
            for (size_t i = 0; i < refs.size(); ++i)
            {
                oldResults[i] = ResolveLinear(refs, refs[i]);
            }
            linear.push_back(oldTimer.ElapsedMs());
            Timer newTimer;
            for (size_t i = 0; i < refs.size(); ++i)
            {
                newResults[i] = manifest.Resolve(refs[i].LogicalPath, refs[i].Kind, refs[i].Variant);
            }
            indexed.push_back(newTimer.ElapsedMs());
            for (size_t i = 0; i < refs.size(); ++i)
            {
                Require(oldResults[i].ShouldUseCooked() && newResults[i].ShouldUseCooked() &&
                        SameReference(oldResults[i].Reference, newResults[i].Reference) &&
                        SameReference(refs[i], newResults[i].Reference), "線形走査と索引で解決した参照が異なります。");
            }
        }
        json.BeginObject("resolve");
        json.WriteNumber("linear_ms", Median(linear));
        json.WriteNumber("indexed_ms", Median(indexed));
        json.EndObject();
    }

    struct ReadSample
    {
        double Total = 0;
        double Read = 0;
        double Copy = 0;
        double Hash = 0;
        double Parse = 0;
        uint64_t Bytes = 0;
        uint64_t HashedBytes = 0;
    };

    // 各方式の戻り値を同じ生成元と直接照合する。照合時間は合計に含めず、戻り値は一件ごとに手放す。
    ReadSample MeasureReads(const DataSet& data, const AssetManifest& manifest,
                            AssetPackageReadMode mode, AssetVerifyMode verify)
    {
        AssetSystem system(data.Root);
        system.SetManifest(manifest);
        system.SetPackageReadMode(mode);
        system.SetVerifyMode(verify);
        ReadSample sample;
        ResetAssetVerifyHashedBytesOnThisThread();
        size_t i = 0;
        for (const auto& pack : data.Packs)
        {
            for (size_t j = 0; j < pack.Index.GetEntryCount(); ++j)
            {
                const auto& ref = data.Refs[i++];
                Timer timer;
                const auto result = system.ResolveAsset(ref.LogicalPath, ref.Kind, ref.Variant);
                sample.Total += timer.ElapsedMs();
                const auto& entry = *pack.Index.GetEntry(j);
                Require(result.UsedCooked(), "パックから資産を読み込めません。");
                Require(result.Blob.GetSize() == entry.StoredSize &&
                        std::memcmp(result.Blob.GetData(), pack.Bytes.data() + entry.DataOffset, entry.StoredSize) == 0,
                        "読み込んだバイト列が生成した資産と一致しません。");
                sample.Bytes += result.PackageBytesRead;
            }
        }
        sample.HashedBytes = GetAssetVerifyHashedBytesOnThisThread();
        return sample;
    }

    void MeasureWholeFileStages(const DataSet& data, ReadSample& sample)
    {
        AssetFileReader reader(data.Root);
        size_t i = 0;
        uint64_t hashed = 0;
        double load = 0;
        for (const auto& pack : data.Packs)
        {
            const size_t count = pack.Index.GetEntryCount();
            for (size_t j = 0; j < count; ++j)
            {
                const auto& ref = data.Refs[i++];
                Timer readTimer;
                const auto file = reader.Read(ref.CookedPackage);
                sample.Read += readTimer.ElapsedMs();
                Require(file.Succeeded() && file.Blob.GetSize() == pack.Bytes.size(), "パック全体を読み込めません。");

                Timer copyTimer;
                const auto copy = AssetBlob::CopyBytes(file.Blob.GetSpan());
                sample.Copy += copyTimer.ElapsedMs();
                Require(copy.GetSize() == file.Blob.GetSize(), "パックを複製できません。");

                for (size_t k = 0; k < count; ++k)
                {
                    const auto& entry = *pack.Index.GetEntry(k);
                    Timer hashTimer;
                    const auto hash = ComputeAssetPackagePayloadHash(file.Blob.GetData() + entry.DataOffset, entry.StoredSize);
                    sample.Hash += hashTimer.ElapsedMs();
                    Require(hash == entry.PayloadHash, "パック内の資産のハッシュが一致しません。");
                    hashed += entry.StoredSize;
                }

                NorvesLib::FileStream::Package package;
                Timer loadTimer;
                const bool parsed = package.LoadFromMemory(file.Blob.GetSpan());
                load += loadTimer.ElapsedMs();
                Require(parsed, "パック全体を解析できません。");
            }
        }
        Require(hashed == sample.HashedBytes, "パック全体の検証バイト数が一致しません。");
        sample.Parse = (std::max)(0.0, load - sample.Copy - sample.Hash);
    }

    void MeasureIndexedStages(const DataSet& data, const AssetManifest& manifest, AssetVerifyMode verify,
                              ReadSample& sample)
    {
        AssetSystem system(data.Root);
        system.SetManifest(manifest);
        system.SetPackageReadMode(AssetPackageReadMode::Indexed);
        system.SetVerifyMode(verify);
        ResetAssetVerifyHashedBytesOnThisThread();
        for (size_t i = 0; i < manifest.GetReferenceCount(); ++i)
        {
            const auto& ref = manifest.GetReference(i);
            const auto before = GetAssetVerifyHashedBytesOnThisThread();
            const auto opened = system.OpenCookedEntry(ref);
            Require(opened.Succeeded(), "索引を使って資産を開けません。");
            sample.Parse += opened.PackageParseMs;
            const auto hashed = GetAssetVerifyHashedBytesOnThisThread() - before;
            if (hashed != 0)
            {
                Require(hashed == opened.Blob.GetSize(), "検証したバイト数が資産の大きさと異なります。");
                Timer timer;
                const auto hash = ComputeAssetPackagePayloadHash(opened.Blob.GetData(), opened.Blob.GetSize());
                sample.Hash += timer.ElapsedMs();
                Require(hash == ref.CookedHash, "索引から読み込んだ資産のハッシュが一致しません。");
            }
        }
        Require(sample.HashedBytes == GetAssetVerifyHashedBytesOnThisThread() &&
                sample.HashedBytes == (verify == AssetVerifyMode::None ? 0 : data.PayloadBytes),
                "索引を使った読み込みで検証バイト数が一致しません。");
        sample.Read = (std::max)(0.0, sample.Total - sample.Hash - sample.Parse);
    }

    void MeasureMode(JsonWriter& json, const char* key, const DataSet& data, const AssetManifest& manifest,
                     AssetPackageReadMode mode, AssetVerifyMode verify, uint32_t repeat)
    {
        const bool whole = mode == AssetPackageReadMode::WholeFile;
        VariableArray<double> total, read, copy, hash, parse;
        uint64_t bytes = 0, hashed = 0;
        for (uint32_t r = 0; r < repeat; ++r)
        {
            auto sample = MeasureReads(data, manifest, mode, verify);
            if (whole)
            {
                MeasureWholeFileStages(data, sample);
            }
            else
            {
                MeasureIndexedStages(data, manifest, verify, sample);
            }
            Require(r == 0 || (bytes == sample.Bytes && hashed == sample.HashedBytes),
                    "繰り返しの途中で読み込みまたは検証のバイト数が変わりました。");
            bytes = sample.Bytes;
            hashed = sample.HashedBytes;
            total.push_back(sample.Total);
            read.push_back(sample.Read);
            copy.push_back(sample.Copy);
            hash.push_back(sample.Hash);
            parse.push_back(sample.Parse);
        }
        json.BeginObject(key);
        json.WriteNumber("total_ms", Median(total));
        json.WriteUInt64("read_bytes", bytes);
        json.WriteUInt64("hashed_bytes", hashed);
        json.WriteNumber("read_ms", Median(read));
        json.WriteNumber("copy_ms", Median(copy));
        json.WriteNumber("hash_ms", Median(hash));
        json.WriteNumber("parse_ms", Median(parse));
        json.BeginObject("method");
        json.WriteString("total", "measured");
        json.WriteString("read", whole ? "measured" : "total_minus_hash_minus_parse");
        json.WriteString("copy", whole ? "measured" : "none");
        json.WriteString("hash", verify == AssetVerifyMode::None ? "none" : "measured");
        json.WriteString("parse", whole ? "load_from_memory_minus_copy_minus_hash" : "measured");
        json.EndObject();
        json.EndObject();
    }

    double Startup(const DataSet& data, uint32_t count, bool share)
    {
        AssetFileReader reader(data.Root);
        Timer timer;
        const auto file = reader.Read(ManifestName);
        Require(file.Succeeded(), "起動時にマニフェストを読み込めません。");
        String text;
        text.append(reinterpret_cast<const char*>(file.Blob.GetData()), file.Blob.GetSize());
        AssetSystem first(data.Root), second(data.Root);
        AssetManifest manifest;
        if (share)
        {
            Require(manifest.LoadFromJsonText(text), "起動時に共有するマニフェストを解析できません。");
            first.SetManifest(manifest);
            second.SetManifest(manifest);
        }
        else
        {
            Require(first.LoadManifestFromJsonText(text) && second.LoadManifestFromJsonText(text),
                    "起動時にマニフェストを個別に解析できません。");
        }
        const double elapsed = timer.ElapsedMs();
        Require(first.GetAssetCount() == count && second.GetAssetCount() == count,
                "起動時のマニフェストの登録件数が異なります。");
        return elapsed;
    }

    void MeasureStartup(JsonWriter& json, const Options& options, const DataSet& data, double registration)
    {
        VariableArray<double> separate, shared;
        for (uint32_t r = 0; r < options.Repeat; ++r)
        {
            separate.push_back(Startup(data, options.Assets, false));
            shared.push_back(Startup(data, options.Assets, true));
        }
        // 個別に解析する二つのシステムに、旧方式の登録時間を一回ずつ加える。
        const double measured = Median(separate);
        json.BeginObject("startup");
        json.WriteNumber("old_ms", measured + 2 * registration);
        json.WriteString("old_method", "two_parses_plus_two_linear_registrations");
        json.WriteNumber("two_parses_ms", measured);
        json.WriteNumber("added_registration_ms", 2 * registration);
        json.WriteNumber("shared_ms", Median(shared));
        json.EndObject();
    }

    void Run(const Options& options)
    {
        WorkFiles files;
        DataSet data;
        Generate(options, data, files);

        JsonWriter json(true);
        json.BeginObject();
        json.WriteUInt64("version", 1);
        json.WriteString("configuration", Diagnostics::GetBuildInfo().Config);
        json.BeginObject("arguments");
        json.WriteUInt64("assets", options.Assets);
        json.WriteUInt64("packs", options.Packs);
        json.WriteUInt64("manifest_refs", options.ManifestRefs);
        json.WriteUInt64("repeat", options.Repeat);
        json.WriteString("out", options.Out);
        json.WriteString("work_dir", options.WorkDir);
        json.EndObject();
        json.WriteUInt64("payload_bytes", data.PayloadBytes);
        json.WriteUInt64("package_bytes", data.PackageBytes);
        json.WriteUInt64("manifest_bytes", data.ManifestText.size());
        json.WriteUInt64("manifest_refs_bytes", data.ExtraText.size());
        json.WriteUInt64("total_bytes", data.PackageBytes + data.ManifestText.size() + data.ExtraText.size());

        json.BeginObject("registration");
        const auto manifest = MeasureManifest(json, "assets", data.ManifestText, data.Refs, options.Assets, options.Repeat);
        MeasureManifest(json, "manifest_refs", data.ExtraText, data.Refs, options.ManifestRefs, options.Repeat);
        References registered;
        const double registration = RegisterLinear(data.Refs, manifest, registered);
        json.WriteNumber("linear_registration_ms", registration);
        json.WriteUInt64("linear_registration_runs", 1);
        json.EndObject();

        MeasureResolve(json, registered, manifest, options.Repeat);
        json.BeginObject("load");
        MeasureMode(json, "whole_file", data, manifest, AssetPackageReadMode::WholeFile, AssetVerifyMode::Full, options.Repeat);
        MeasureMode(json, "indexed_none", data, manifest, AssetPackageReadMode::Indexed, AssetVerifyMode::None, options.Repeat);
        MeasureMode(json, "indexed_index_only", data, manifest, AssetPackageReadMode::Indexed, AssetVerifyMode::IndexOnly, options.Repeat);
        json.EndObject();
        MeasureStartup(json, options, data, registration);
        json.EndObject();

        Require(files.Cleanup(), "作業ファイルが残っています。");
        Require(json.IsComplete(), "計測結果を JSON に変換できません。");
        Require(Platform::WriteFileAtomic(options.Out, AsBytes(json.ToString()), false).bSuccess,
                "計測結果の JSON を書き込めません。出力先を確認してください。");
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Options options;
        if (!ParseArguments(argc, argv, options))
        {
            std::fputs("使い方  PackageBenchmark --out <JSON のパス> --work-dir <作業フォルダ> "
                       "[--assets <資産数>] [--packs <パック数>] [--manifest-refs <参照数>] [--repeat <回数>]\n"
                       "各数は正の整数で、パック数は資産数以下で指定してください。同じ引数は一度だけ指定できます。\n", stderr);
            return 2;
        }
        Run(options);
        return 0;
    }
    catch (const char* message)
    {
        std::fprintf(stderr, "%s\n", message);
    }
    catch (...)
    {
        std::fputs("計測中に例外が発生しました。\n", stderr);
    }
    return 1;
}
#else
int wmain()
{
    std::fputs("計測には Debug または RelWithDebInfo の構成を使用してください。\n", stderr);
    return 1;
}
#endif
