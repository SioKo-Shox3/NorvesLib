// 合成したマニフェストと NVPKG v1 を使い、登録・解決・読み込み・起動の時間を測る。
#include "Asset/AssetSystem.h"
#include "Asset/PackageIndex.h"
#include "Asset/PackageSource.h"
#include "Container/UnorderedMap.h"
#include "Debug/Stats.h"
#include "Diagnostics/BuildInfo.h"
#include "FileStream/FileStream.h"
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
#include <limits>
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
        // 偶数回でも実測した一回を返す。中央の二回のうち長い方を使う。
        return values[values.size() / 2];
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
               a.CookedVersion == b.CookedVersion && a.bHasSkeletalMetadata == b.bHasSkeletalMetadata &&
               a.bHasRigSplitMetadata == b.bHasRigSplitMetadata && a.bHasVideoMetadata == b.bHasVideoMetadata &&
               a.PreservedMetadataJson == b.PreservedMetadataJson &&
               a.bHasProvenance == b.bHasProvenance && a.Provenance == b.Provenance;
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
        json.BeginObject(key);
        json.WriteNumber("json_parse_ms", Median(parse));
        json.WriteNumber("load_from_json_text_ms", Median(load));
        json.WriteUInt64("reference_count", manifest.GetReferenceCount());
#if NORVES_ENABLE_STATS
        const auto stats = manifest.ComputeIndexStats();
        Require(stats.ReferenceCount == count, "索引とマニフェストの参照数が一致しません。");
        json.WriteUInt64("slot_count", stats.SlotCount);
        json.WriteUInt64("total_probes", stats.TotalProbes);
        json.WriteUInt64("max_probes", stats.MaxProbes);
        json.WriteNumber("average_probes", static_cast<double>(stats.TotalProbes) / stats.ReferenceCount);
#endif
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

    String ManifestString(const JsonValue& object, const char* key)
    {
        const auto value = object.FindMember(key);
        Require(value.IsString(), "マニフェストの文字列の欄が不正です。");
        const auto& text = value.AsString();
        for (const auto character : text)
        {
            Require(character >= 0x20 && character <= 0x7e, "マニフェストに印字できない文字があります。");
        }
        return text;
    }

    uint32_t ManifestNumber(const JsonValue& object, const char* key)
    {
        const auto value = object.FindMember(key);
        const uint32_t number = value.AsUInt32(UINT32_MAX);
        Require(value.IsNumber() && value.AsNumber(-1.0) == number, "マニフェストの数値の欄が不正です。");
        return number;
    }

    String LogicalPath(const String& input)
    {
        const auto path = AssetPath::Normalize(input);
        Require(path.IsValid() && !path.IsAbsolute() && path.HasLogicalPath(), "論理パスが不正です。");
        return path.GetLogicalPath();
    }

    // 合成データの必須欄を旧版と同じ順に読み、追加のたびに登録済みの全件のキーを作り直す。
    References LoadLinear(const String& text)
    {
        JsonDocument document;
        Require(JsonDocument::TryParse(text, document), "旧方式で JSON を解析できません。");
        const auto root = document.GetRoot();
        Require(root.IsObject() && ManifestNumber(root, "version") == 1, "マニフェストの形式が不正です。");
        const auto assets = root.FindMember("assets");
        Require(assets.IsArray(), "マニフェストに資産の一覧がありません。");
        References registered;
        for (size_t i = 0; i < assets.GetArraySize(); ++i)
        {
            const auto item = assets.GetArrayElement(i);
            Require(item.IsObject(), "マニフェストの項目が不正です。");
            AssetCookedReference ref;
            const String path = ManifestString(item, "logical_path");
            const String kind = ManifestString(item, "kind");
            const String sourceHash = ManifestString(item, "source_hash");
            ref.Variant = ManifestString(item, "variant");
            ref.Format = ManifestString(item, "format");
            const String package = ManifestString(item, "cooked_package");
            const String name = ManifestString(item, "entry_name");
            ref.EntryTypeText = ManifestString(item, "entry_type");
            const String cookedHash = ManifestString(item, "cooked_hash");
            ref.CookedVersion = ManifestNumber(item, "cooked_version");

            ref.LogicalPath = LogicalPath(path);
            ref.CookedPackage = LogicalPath(package);
            ref.EntryName = LogicalPath(name);
            Require(TryParseAssetKind(kind, ref.Kind) && ref.Kind != AssetKind::Unknown &&
                    TryParseAssetHashHex(sourceHash, ref.SourceHash) && TryParseAssetHashHex(cookedHash, ref.CookedHash) &&
                    !ref.Variant.empty() && !ref.Format.empty() &&
                    TryParseAssetPackageFourCCText(ref.EntryTypeText, ref.EntryType),
                    "旧方式でマニフェストの項目を変換できません。");
            ref.SourceHashHex = sourceHash;
            ref.CookedHashHex = cookedHash;

            const String key = DuplicateKey(ref);
            for (const auto& existing : registered)
            {
                Require(DuplicateKey(existing) != key, "旧方式の登録で参照の重複を検出しました。");
            }
            registered.push_back(ref);
        }
        return registered;
    }

    References MeasureLinearLoad(JsonWriter& json, const String& text, const AssetManifest& manifest, uint32_t repeat)
    {
        VariableArray<double> loads;
        References registered;
        for (uint32_t r = 0; r < repeat; ++r)
        {
            Timer timer;
            auto refs = LoadLinear(text);
            loads.push_back(timer.ElapsedMs());
            Require(refs.size() == manifest.GetReferenceCount(), "旧方式と新方式で登録件数が異なります。");
            for (size_t i = 0; i < refs.size(); ++i)
            {
                Require(SameReference(refs[i], manifest.GetReference(i)), "旧方式と新方式で登録結果が異なります。");
            }
            registered = std::move(refs);
        }
        json.WriteNumber("linear_load_ms", Median(loads));
        return registered;
    }

    AssetManifestResolveResult ResolveLinear(const References& refs, const AssetCookedReference& request)
    {
        const auto path = LogicalPath(request.LogicalPath);
        for (const auto& ref : refs)
        {
            if (ref.LogicalPath == path && ref.Kind == request.Kind && ref.Variant == request.Variant)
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
        int64_t Total = 0;
        int64_t Lookup = 0;
        int64_t Read = 0;
        int64_t Copy = 0;
        int64_t Hash = 0;
        int64_t Parse = 0;
        int64_t AssetSystemTicks = 0;
        uint64_t Bytes = 0;
        uint64_t HashedBytes = 0;
    };

    // 直前の区間の終点を次の始点にする。全体も同じ時計の最初と最後の差で測る。
    struct StageTimer
    {
        ReadSample& Sample;
        int64_t Start = FrameTimeline::NowTicks();
        int64_t Boundary = Start;
        int64_t* Current = &Sample.Lookup;

        void SwitchTo(int64_t& next)
        {
            const auto now = FrameTimeline::NowTicks();
            *Current += now - Boundary;
            Boundary = now;
            Current = &next;
        }

        void Finish()
        {
            const auto end = FrameTimeline::NowTicks();
            *Current += end - Boundary;
            Sample.Total += end - Start;
        }
    };

    template<typename T>
    T ReadField(const uint8_t* bytes, size_t offset)
    {
        static_assert(std::endian::native == std::endian::little);
        T value;
        std::memcpy(&value, bytes + offset, sizeof(value));
        return value;
    }

    using PackageEntries = VariableArray<NorvesLib::FileStream::PackageEntry>;

    // ヘッダと表の範囲だけを公開関数で検査し、索引を作らずに記録を先頭から読む。
    PackageEntries ParseWholeFile(const AssetBlob& copy, StageTimer& timer)
    {
        using namespace AssetPackageFormatV1;
        const auto* bytes = copy.GetData();
        const auto payload = PackageIndex::GetRequiredPrefixSize(copy.GetSpan());
        Require(payload != 0 && ReadField<uint64_t>(bytes, HeaderOffset::PackageSize) == copy.GetSize(),
                "パックのヘッダが不正です。");
        const auto count = ReadField<uint32_t>(bytes, HeaderOffset::EntryCount);
        const auto table = ReadField<uint64_t>(bytes, HeaderOffset::EntryTableOffset);
        const auto names = ReadField<uint64_t>(bytes, HeaderOffset::NameTableOffset);
        const auto namesEnd = names + ReadField<uint64_t>(bytes, HeaderOffset::NameTableSize);
        const auto alignment = ReadField<uint32_t>(bytes, HeaderOffset::Alignment);
        PackageEntries entries;
        entries.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto* record = bytes + table + i * EntryRecordSize;
            const auto nameOffset = ReadField<uint64_t>(record, EntryOffset::NameOffset);
            const auto nameSize = ReadField<uint32_t>(record, EntryOffset::NameSize);
            const auto type = ReadField<AssetPackageFourCC>(record, EntryOffset::Type);
            const auto compression = ReadField<AssetPackageCompression>(record, EntryOffset::Compression);
            const auto flags = ReadField<uint32_t>(record, EntryOffset::Flags);
            const auto offset = ReadField<uint64_t>(record, EntryOffset::DataOffset);
            const auto size = ReadField<uint64_t>(record, EntryOffset::StoredSize);
            const auto unpacked = ReadField<uint64_t>(record, EntryOffset::UncompressedSize);
            const auto hash = ReadField<uint64_t>(record, EntryOffset::PayloadHash);
            Require(nameSize && compression == AssetPackageCompression::None && flags == 0 &&
                    ReadField<uint64_t>(record, EntryOffset::Reserved0) == 0 && size == unpacked &&
                    offset % alignment == 0 && offset >= payload && offset <= copy.GetSize() &&
                    size <= copy.GetSize() - offset && nameOffset >= names && nameOffset <= namesEnd &&
                    nameSize <= namesEnd - nameOffset, "パックの記録が不正です。");

            String name;
            name.reserve(nameSize);
            for (uint32_t j = 0; j < nameSize; ++j)
            {
                const char c = static_cast<char>(bytes[nameOffset + j]);
                Require(c != 0, "エントリ名にヌル文字があります。");
                name.push_back(c);
            }
            for (const auto& previous : entries)
            {
                Require(previous.Name != name || previous.Type != type, "パック内に同じ名前と種別の記録があります。");
            }
            timer.SwitchTo(timer.Sample.Hash);
            Require(HashAssetPayloadForVerify(bytes + offset, size) == hash, "パック内の資産のハッシュが一致しません。");
            timer.SwitchTo(timer.Sample.Parse);
            entries.push_back({name, type, compression, offset, size, unpacked, hash});
        }
        return entries;
    }

    AssetReadRequest MakePackageReadRequest(const AssetCookedReference& ref)
    {
        AssetReadRequest file;
        file.InputPath = ref.CookedPackage;
        file.AssetRoot = {};
        file.bAllowAbsolutePath = false;
        file.MaxReadBytes = UINT64_MAX; // ResolveAsset の既定の読み込み上限
        return file;
    }

    // パスの解決を検索の段で済ませ、AssetFileReader の全体読み込みと同じ手順で読む。
    AssetBlob ReadResolvedWholeFile(const String& absolute, uint64_t maxReadBytes)
    {
        using namespace NorvesLib::FileStream;
        Container::WideString wide;
        Require(!absolute.empty() && Platform::Utf8ToWide(absolute.data(), absolute.size(), wide),
                "パックのパスを変換できません。");
        auto stream = FileStream::Create(absolute, FileMode::Read, FileAccess::Read, FileShare::Read);
        Require(stream && stream->IsOpen(), "パックを開けません。");
        const int64_t fileSize = stream->GetSize();
        Require(fileSize >= 0 && static_cast<uint64_t>(fileSize) <= SIZE_MAX &&
                static_cast<uint64_t>(fileSize) <= maxReadBytes, "パックの大きさが不正です。");

        const auto size = static_cast<size_t>(fileSize);
        auto bytes = Container::MakeShared<AssetBlob::ByteArray>();
        bytes->resize(size);
        size_t bytesRead = 0;
        while (bytesRead < size)
        {
            const auto chunk = (std::min)(size - bytesRead,
                                          static_cast<size_t>((std::numeric_limits<std::streamsize>::max)()));
            const auto count = stream->Read(bytes->data() + bytesRead, chunk);
            Require(count != 0, "パック全体を読み込めません。");
            bytesRead += count;
        }
        auto blob = AssetBlob::FromOwnedBytes(bytes, absolute);
        Require(blob.IsValid() && blob.GetSize() == bytesRead, "読み込んだパックを保持できません。");
        return blob;
    }

    AssetBlob ReadWholeFile(const AssetFileReader& reader, const References& refs,
                            const AssetCookedReference& request, StageTimer& timer)
    {
        const auto resolved = ResolveLinear(refs, request);
        Require(resolved.ShouldUseCooked(), "線形走査で資産を解決できません。");
        const auto& ref = resolved.Reference;
        const auto file = MakePackageReadRequest(ref);
        const auto path = reader.ResolvePath(file);
        Require(path.Status == AssetReadStatus::Success, "パックのパスを解決できません。");
        const auto& absolute = path.Path.GetResolvedPath();
        timer.SwitchTo(timer.Sample.Read);
        const auto package = ReadResolvedWholeFile(absolute, file.MaxReadBytes);
        timer.Sample.Bytes += package.GetSize();
        timer.SwitchTo(timer.Sample.Copy);
        const auto copy = AssetBlob::CopyBytes(package.GetSpan());
        Require(copy.IsValid() && copy.GetSize() == package.GetSize(), "パックを複製できません。");
        timer.SwitchTo(timer.Sample.Parse);
        const auto entries = ParseWholeFile(copy, timer);
        timer.SwitchTo(timer.Sample.Lookup);
        for (const auto& entry : entries)
        {
            if (entry.Name == ref.EntryName && entry.Type == ref.EntryType)
            {
                Require(entry.PayloadHash == ref.CookedHash, "パックのハッシュがマニフェストと異なります。");
                auto blob = copy.TryCreateSubBlob(entry.DataOffset, entry.StoredSize);
                timer.Finish();
                return blob;
            }
        }
        throw "パック内に指定された資産がありません。";
    }

    struct PathHash
    {
        size_t operator()(const String& path) const noexcept
        {
            return ComputeAssetPackagePayloadHash(reinterpret_cast<const uint8_t*>(path.data()), path.size());
        }
    };

    struct EntryKey
    {
        Container::AnsiStringView Name;
        AssetPackageFourCC Type;

        bool operator==(const EntryKey&) const = default;

        struct Hash
        {
            size_t operator()(const EntryKey& key) const noexcept
            {
                return ComputeAssetPackagePayloadHash(reinterpret_cast<const uint8_t*>(key.Name.data()),
                                                      key.Name.size()) ^ key.Type;
            }
        };
    };

    struct CachedIndex
    {
        Platform::FileInfo Info;
        PackageIndex Index;
        // キーの名前は、このパックの索引が所有する。
        Container::UnorderedMap<EntryKey, bool, EntryKey::Hash> Verified{0};
    };

    // 生成したパックは計測中に更新しない。属性が変わった場合は計測を中止する。
    struct IndexCache
    {
        FilePackageSourceCache Sources;
        Container::UnorderedMap<String, CachedIndex, PathHash> Packages{0};

        auto Open(const String& path, const Platform::FileInfo& info)
        {
            auto source = Sources.Acquire(path);
            Require(source && source->GetSize() == info.Size && source->GetLastWriteTime() == info.LastWriteTime,
                    "計測開始時と同じパックを開けません。");
            return source;
        }

        CachedIndex& Acquire(const String& path, StageTimer& timer)
        {
            using namespace AssetPackageFormatV1;
            timer.SwitchTo(timer.Sample.Read);
            Platform::FileInfo info;
            Require(Platform::GetFileInfo(path, info).bSuccess, "パックの属性を取得できません。");
            timer.SwitchTo(timer.Sample.Lookup);
            const auto [it, inserted] = Packages.try_emplace(path);
            auto& cached = it->second;
            if (!inserted)
            {
                Require(cached.Info.Size == info.Size && cached.Info.LastWriteTime == info.LastWriteTime,
                        "計測中にパックが更新されました。");
                return cached;
            }
            cached.Info = info;
            timer.SwitchTo(timer.Sample.Read);
            auto source = Open(path, info);
            uint8_t header[HeaderSize];
            Require(source->ReadRange(0, HeaderSize, header), "パックのヘッダを読み込めません。");
            timer.SwitchTo(timer.Sample.Parse);
            Require(std::memcmp(header, Magic, MagicSize) == 0, "パックの識別子が不正です。");
            const auto size = PackageIndex::GetRequiredPrefixSize({header, HeaderSize});
            Require(size >= HeaderSize && size <= info.Size, "パックの先頭部分の大きさが不正です。");
            timer.SwitchTo(timer.Sample.Read);
            uint8_t* bytes = nullptr;
            const auto prefix = AssetBlob::AllocateUninitialized(size, bytes);
            Require(prefix.IsValid(), "パックの先頭部分の領域を確保できません。");
            timer.SwitchTo(timer.Sample.Copy);
            std::memcpy(bytes, header, HeaderSize);
            timer.SwitchTo(timer.Sample.Read);
            Require(source->ReadRange(HeaderSize, size - HeaderSize, bytes + HeaderSize),
                    "パックの先頭部分を読み込めません。");
            timer.Sample.Bytes += size;
            source.reset();

            timer.SwitchTo(timer.Sample.Parse);
            Require(PackageIndex::Build(prefix.GetSpan(), info.Size, cached.Index) == PackageIndexBuildStatus::Success,
                    "パックの索引を作成できません。");
            cached.Verified.reserve(cached.Index.GetEntryCount());
            for (size_t i = 0; i < cached.Index.GetEntryCount(); ++i)
            {
                const auto& entry = *cached.Index.GetEntry(i);
                cached.Verified.emplace(EntryKey{entry.Name, entry.Type}, false);
            }
            timer.SwitchTo(timer.Sample.Lookup);
            return cached;
        }

        AssetBlob ReadIndexed(const AssetFileReader& reader, const AssetManifest& manifest,
                              const AssetCookedReference& request, AssetVerifyMode verify, StageTimer& timer)
        {
            const auto resolved = manifest.Resolve(request.LogicalPath, request.Kind, request.Variant);
            Require(resolved.ShouldUseCooked(), "マニフェストの索引で資産を解決できません。");
            const auto& ref = resolved.Reference;
            const auto file = MakePackageReadRequest(ref);
            const auto path = reader.ResolvePath(file);
            Require(path.Status == AssetReadStatus::Success, "パックのパスを解決できません。");
            const auto& absolute = path.Path.GetResolvedPath();
            auto& cached = Acquire(absolute, timer);
            PackageIndexEntry entry;
            Require(cached.Index.Find(ref.EntryName, ref.EntryType, entry), "索引に指定された資産がありません。");
            bool* flagToSet = nullptr;
            if (verify == AssetVerifyMode::IndexOnly)
            {
                auto& flag = cached.Verified.at(EntryKey{entry.Name, entry.Type});
                flagToSet = flag ? nullptr : &flag;
            }
            Require(entry.PayloadHash == ref.CookedHash, "索引のハッシュがマニフェストと異なります。");

            timer.SwitchTo(timer.Sample.Read);
            auto source = Open(absolute, cached.Info);
            uint8_t* bytes = nullptr;
            auto blob = AssetBlob::AllocateUninitialized(entry.StoredSize, bytes);
            Require(blob.IsValid() && source->ReadRange(entry.DataOffset, entry.StoredSize, bytes),
                    "索引で指定された範囲を読み込めません。");
            source.reset();
            timer.Sample.Bytes += entry.StoredSize;
            if (flagToSet)
            {
                timer.SwitchTo(timer.Sample.Hash);
                Require(HashAssetPayloadForVerify(bytes, entry.StoredSize) == entry.PayloadHash,
                        "読み込んだ資産のハッシュが索引と異なります。");
                *flagToSet = true;
            }
            timer.Finish();
            return blob;
        }
    };

    ReadSample MeasureReads(const DataSet& data, const References& refs, const AssetManifest& manifest,
                            AssetPackageReadMode mode, AssetVerifyMode verify)
    {
        AssetSystem system(data.Root);
        system.SetManifest(manifest);
        system.SetPackageReadMode(mode);
        system.SetVerifyMode(verify);
        AssetFileReader reader(data.Root);
        IndexCache cache;
        ReadSample sample;
        size_t i = 0;
        for (const auto& pack : data.Packs)
        {
            for (size_t j = 0; j < pack.Index.GetEntryCount(); ++j)
            {
                const auto& ref = data.Refs[i++];
                ResetAssetVerifyHashedBytesOnThisThread();
                const auto start = FrameTimeline::NowTicks();
                const auto result = system.ResolveAsset(ref.LogicalPath, ref.Kind, ref.Variant);
                sample.AssetSystemTicks += FrameTimeline::NowTicks() - start;
                const auto hashed = GetAssetVerifyHashedBytesOnThisThread();

                const auto before = sample.Bytes;
                ResetAssetVerifyHashedBytesOnThisThread();
                StageTimer timer{sample};
                const auto blob = mode == AssetPackageReadMode::WholeFile
                    ? ReadWholeFile(reader, refs, ref, timer)
                    : cache.ReadIndexed(reader, manifest, ref, verify, timer);

                const auto& entry = *pack.Index.GetEntry(j);
                Require(result.UsedCooked() && blob.IsValid() && result.Blob.GetSize() == entry.StoredSize &&
                        blob.GetSize() == entry.StoredSize &&
                        std::memcmp(blob.GetData(), result.Blob.GetData(), entry.StoredSize) == 0 &&
                        std::memcmp(blob.GetData(), pack.Bytes.data() + entry.DataOffset, entry.StoredSize) == 0,
                        "段ごとの処理、ResolveAsset、生成した資産の中身が一致しません。");
                Require(sample.Bytes - before == result.PackageBytesRead &&
                        GetAssetVerifyHashedBytesOnThisThread() == hashed,
                        "段ごとの処理と ResolveAsset で読み込みまたは検証のバイト数が異なります。");
                sample.HashedBytes += hashed;
            }
        }
        Require(i == refs.size() && sample.Total == sample.Lookup + sample.Read + sample.Copy + sample.Hash + sample.Parse,
                "資産の件数または計測区間の合計が一致しません。");
        if (mode == AssetPackageReadMode::Indexed)
        {
            Require(cache.Packages.size() == data.Packs.size() &&
                    sample.HashedBytes == (verify == AssetVerifyMode::None ? 0 : data.PayloadBytes),
                    "パックの索引数または検証バイト数が一致しません。");
        }
        return sample;
    }

    void MeasureMode(JsonWriter& json, const char* key, const DataSet& data, const References& refs,
                     const AssetManifest& manifest, AssetPackageReadMode mode, AssetVerifyMode verify, uint32_t repeat)
    {
        VariableArray<ReadSample> samples;
        for (uint32_t r = 0; r < repeat; ++r)
        {
            const auto sample = MeasureReads(data, refs, manifest, mode, verify);
            Require(r == 0 || (samples.front().Bytes == sample.Bytes && samples.front().HashedBytes == sample.HashedBytes),
                    "繰り返しの途中で読み込みまたは検証のバイト数が変わりました。");
            samples.push_back(sample);
        }
        // 偶数回では中央の二回のうち長い方を選び、参考値も含めて同じ回の値を使う。
        std::sort(samples.begin(), samples.end(), [](const ReadSample& a, const ReadSample& b)
        {
            return a.Total < b.Total;
        });
        const auto& sample = samples[samples.size() / 2];
        const double scale = 1000.0 / FrameTimeline::TicksPerSecond() / refs.size();
        json.BeginObject(key);
        json.WriteUInt64("asset_count", refs.size());
        json.WriteUInt64("read_bytes", sample.Bytes);
        json.WriteUInt64("hashed_bytes", sample.HashedBytes);
        json.WriteString("timing_scope", "tool_stages_in_resolve_order_and_separate_asset_system_timing");
        json.BeginObject("per_asset");
        json.WriteNumber("total_ms", sample.Total * scale);
        json.WriteNumber("lookup_ms", sample.Lookup * scale);
        json.WriteNumber("read_ms", sample.Read * scale);
        json.WriteNumber("copy_ms", sample.Copy * scale);
        json.WriteNumber("hash_ms", sample.Hash * scale);
        json.WriteNumber("parse_ms", sample.Parse * scale);
        json.EndObject();
        json.WriteNumber("asset_system_per_asset_ms", sample.AssetSystemTicks * scale);
        json.EndObject();
    }

    String ReadManifest(const AssetFileReader& reader)
    {
        const auto file = reader.Read(ManifestName);
        Require(file.Succeeded(), "起動時にマニフェストを読み込めません。");
        String text;
        text.append(reinterpret_cast<const char*>(file.Blob.GetData()), file.Blob.GetSize());
        return text;
    }

    void MeasureStartup(JsonWriter& json, const Options& options, const DataSet& data)
    {
        AssetFileReader reader(data.Root);
        VariableArray<double> separate, shared;
        for (uint32_t r = 0; r < options.Repeat; ++r)
        {
            Timer oldTimer;
            const auto oldText = ReadManifest(reader);
            const auto oldFirst = LoadLinear(oldText);
            const auto oldSecond = LoadLinear(oldText);
            separate.push_back(oldTimer.ElapsedMs());

            AssetSystem first(data.Root), second(data.Root);
            AssetManifest manifest;
            Timer sharedTimer;
            const auto sharedText = ReadManifest(reader);
            Require(manifest.LoadFromJsonText(sharedText), "起動時に共有するマニフェストを解析できません。");
            first.SetManifest(manifest);
            second.SetManifest(manifest);
            shared.push_back(sharedTimer.ElapsedMs());

            Require(oldFirst.size() == options.Assets && oldSecond.size() == options.Assets &&
                    first.GetAssetCount() == options.Assets && second.GetAssetCount() == options.Assets,
                    "起動時のマニフェストの登録件数が異なります。");
            for (size_t i = 0; i < options.Assets; ++i)
            {
                Require(SameReference(oldFirst[i], first.GetAssetReference(i)) &&
                        SameReference(oldSecond[i], second.GetAssetReference(i)), "起動時の登録結果が異なります。");
            }
        }
        json.BeginObject("startup");
        json.WriteNumber("old_ms", Median(separate));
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
        const auto registered = MeasureLinearLoad(json, data.ManifestText, manifest, options.Repeat);
        json.EndObject();

        MeasureResolve(json, registered, manifest, options.Repeat);
        json.BeginObject("load");
        MeasureMode(json, "whole_file", data, registered, manifest, AssetPackageReadMode::WholeFile, AssetVerifyMode::Full, options.Repeat);
        MeasureMode(json, "indexed_none", data, registered, manifest, AssetPackageReadMode::Indexed, AssetVerifyMode::None, options.Repeat);
        MeasureMode(json, "indexed_index_only", data, registered, manifest, AssetPackageReadMode::Indexed, AssetVerifyMode::IndexOnly, options.Repeat);
        json.EndObject();
        MeasureStartup(json, options, data);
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
