// シェーダーの内容から鍵を作り、ディスクキャッシュと配布用バンドルの読み書きと検査を行う。
#include "Rendering/ShaderBinaryCache.h"
#include "Container/Map.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using Container::VariableArray;
        using ByteView = Container::Span<const uint8_t>;
        namespace Bundle = Asset::ShaderBundleFormatV0;
        namespace Header = Bundle::HeaderOffset;
        namespace Record = Bundle::IndexRecordOffset;
        namespace Disk = ShaderDiskCacheFormatV0;
        namespace DiskHeader = Disk::HeaderOffset;

        struct StageName
        {
            RHI::ShaderStage Stage;
            const char* Name;
        };

        constexpr StageName StageNames[] = {
            {RHI::ShaderStage::Vertex, "vertex"},
            {RHI::ShaderStage::Hull, "hull"},
            {RHI::ShaderStage::Domain, "domain"},
            {RHI::ShaderStage::Geometry, "geometry"},
            {RHI::ShaderStage::Pixel, "pixel"},
            {RHI::ShaderStage::Compute, "compute"},
            {RHI::ShaderStage::RayGen, "raygen"},
            {RHI::ShaderStage::Miss, "miss"},
            {RHI::ShaderStage::ClosestHit, "closesthit"},
            {RHI::ShaderStage::AnyHit, "anyhit"},
            {RHI::ShaderStage::Intersection, "intersection"},
            {RHI::ShaderStage::Callable, "callable"}
        };

        // 構造体の詰め物や読み書きする位置のアラインメントに依存させない。
        template<typename T>
        T ReadLe(const uint8_t* bytes) noexcept
        {
            T value;
            std::memcpy(&value, bytes, sizeof(T));
            if constexpr (std::endian::native == std::endian::big)
            {
                return std::byteswap(value);
            }
            return value;
        }

        template<typename T>
        void WriteLe(uint8_t* bytes, T value) noexcept
        {
            if constexpr (std::endian::native == std::endian::big)
            {
                value = std::byteswap(value);
            }
            std::memcpy(bytes, &value, sizeof(T));
        }

        ByteView AsBytes(const String& text) noexcept
        {
            return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
        }

        void HashField(ShaderCacheKey& key, ByteView field) noexcept
        {
            uint8_t length[sizeof(uint64_t)];
            WriteLe<uint64_t>(length, field.size());
            key.Hi = ComputeFnv1a64(field, ComputeFnv1a64(length, key.Hi));
            key.Lo = ComputeFnv1a64(field, ComputeFnv1a64(length, key.Lo));
        }

        // 書き出し、読み込み、検索のいずれでも終端文字に頼らず、同じ順で比較する。
        int CompareEntries(uint64_t leftVariant, ByteView left, uint64_t rightVariant, ByteView right) noexcept
        {
            if (leftVariant != rightVariant)
            {
                return leftVariant < rightVariant ? -1 : 1;
            }
            const size_t common = (std::min)(left.size(), right.size());
            const int order = common == 0 ? 0 : std::memcmp(left.data(), right.data(), common);
            if (order != 0)
            {
                return order;
            }
            return (left.size() > right.size()) - (left.size() < right.size());
        }
    } // namespace

    uint64_t ComputeFnv1a64(ByteView bytes, uint64_t seed) noexcept
    {
        for (const uint8_t byte : bytes)
        {
            seed = (seed ^ byte) * Bundle::Fnv1a64Prime;
        }
        return seed;
    }

    String ShaderCacheKeyToHex(const ShaderCacheKey& key)
    {
        constexpr char Digits[] = "0123456789abcdef";
        String hex(32, '0');
        for (size_t i = 0; i < 16; ++i)
        {
            const size_t shift = (15 - i) * 4;
            hex[i] = Digits[(key.Hi >> shift) & 0xf];
            hex[16 + i] = Digits[(key.Lo >> shift) & 0xf];
        }
        return hex;
    }

    ShaderCacheKey ComputeShaderCacheKey(const String& expandedSource, RHI::ShaderStage stage, const String& entryPoint,
                                         const String& toolchainFingerprint, const String& variantFingerprint, const String& defines)
    {
        const char* stageName = GetShaderStageManifestName(stage);
        if (!stageName)
        {
            return {};
        }

        ShaderCacheKey key{Bundle::Fnv1a64OffsetBasis, Bundle::KeySecondSeed};
        HashField(key, AsBytes(expandedSource));
        HashField(key, {reinterpret_cast<const uint8_t*>(stageName), std::strlen(stageName)});
        HashField(key, AsBytes(entryPoint));
        HashField(key, AsBytes(toolchainFingerprint));
        HashField(key, AsBytes(variantFingerprint));
        HashField(key, AsBytes(defines));
        return key;
    }

    const char* GetShaderStageManifestName(RHI::ShaderStage stage) noexcept
    {
        for (const auto& item : StageNames)
        {
            if (item.Stage == stage)
            {
                return item.Name;
            }
        }
        return nullptr;
    }

    bool TryParseShaderStageManifestName(const String& name, RHI::ShaderStage& outStage) noexcept
    {
        for (const auto& item : StageNames)
        {
            if (name == item.Name)
            {
                outStage = item.Stage;
                return true;
            }
        }
        return false;
    }

    String NormalizeShaderFileName(const String& filename)
    {
        String normalized = filename;
        for (size_t i = 0; i < normalized.size(); ++i)
        {
            if (normalized[i] == '\\')
            {
                normalized[i] = '/';
            }
        }
        return normalized;
    }

    String MakeShaderFileNameRelativeToDirectory(const String& filename, const String& shaderDirectory)
    {
        if (shaderDirectory.empty() || !Platform::IsAbsolutePath(filename))
        {
            return NormalizeShaderFileName(filename);
        }

        // 比較用のパスだけを整理し、置き場の外なら元の経路を保つ。
        String absoluteDirectory;
        const bool bResolved = !Platform::IsAbsolutePath(shaderDirectory) &&
            Platform::GetAbsolutePath(shaderDirectory, absoluteDirectory) == 0 && !absoluteDirectory.empty();
        String directory = Platform::NormalizePathLexically(bResolved ? absoluteDirectory : shaderDirectory, '/');
        if (directory.back() != '/')
        {
            directory += '/';
        }

        const String normalized = Platform::NormalizePathLexically(filename, '/');
        if (normalized.size() <= directory.size() || normalized[directory.size()] == '/')
        {
            return NormalizeShaderFileName(filename);
        }

        // 置き場の比較では ASCII の大文字と小文字を区別しない。相対名は元の表記を保つ。
        const auto lowerAscii = [](char c)
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        };
        for (size_t i = 0; i < directory.size(); ++i)
        {
            if (lowerAscii(normalized[i]) != lowerAscii(directory[i]))
            {
                return NormalizeShaderFileName(filename);
            }
        }
        return normalized.substr(directory.size());
    }

    String MakeShaderBundleEntryName(const String& filename, RHI::ShaderStage stage, const String& entryPoint)
    {
        const char* stageName = GetShaderStageManifestName(stage);
        if (!stageName)
        {
            return {};
        }
        String name = NormalizeShaderFileName(filename);
        name += Bundle::EntryNameSeparator;
        name += stageName;
        name += Bundle::EntryNameSeparator;
        name += entryPoint;
        return name;
    }

    String MakeShaderVariantFingerprint(const String& compilerVariant, DepthConventionMode depthMode)
    {
        return compilerVariant + (DepthConvention::IsReversed(depthMode) ? ";depth=reversed" : ";depth=standard");
    }

    bool IsPlausibleSpirv(ByteView bytes) noexcept
    {
        return bytes.size() >= 5 * sizeof(uint32_t) && bytes.size() % Bundle::SpirvAlignment == 0 &&
               ReadLe<uint32_t>(bytes.data()) == Bundle::SpirvMagic;
    }

    bool ShaderDiskCache::Initialize(const String& directory)
    {
        String path = Platform::NormalizePathLexically(directory, '/');
        if (directory.empty() || path.empty() || !Platform::CreateDirectories(path).bSuccess)
        {
            m_Directory.clear();
            return false;
        }
        if (path.back() != '/')
        {
            path += '/';
        }
        m_Directory = std::move(path);
        return true;
    }

    bool ShaderDiskCache::IsEnabled() const noexcept
    {
        return !m_Directory.empty();
    }

    const String& ShaderDiskCache::GetDirectory() const noexcept
    {
        return m_Directory;
    }

    String ShaderDiskCache::GetEntryPath(const ShaderCacheKey& key) const
    {
        return Platform::JoinPath(m_Directory, ShaderCacheKeyToHex(key) + ".spv");
    }

    bool ShaderDiskCache::TryRead(const ShaderCacheKey& key, VariableArray<uint8_t>& outSpirv) const
    {
        outSpirv.clear();
        if (!IsEnabled())
        {
            return false;
        }
        const String path = GetEntryPath(key);
        if (!Platform::FileExists(path))
        {
            return false;
        }

        const auto discard = [&path]([[maybe_unused]] const char* reason)
        {
            NORVES_LOG_WARNING("ShaderDiskCache", "シェーダーキャッシュ「%s」を破棄します。%s", path.c_str(), reason);
            Platform::DeleteFileIfExists(path);
            return false;
        };

        VariableArray<uint8_t> bytes;
        if (!Platform::ReadFileBytes(path, bytes).bSuccess)
        {
            return discard("ファイルを読み込めません。");
        }
        const uint8_t* header = bytes.data();
        if (bytes.size() < Disk::HeaderSize)
        {
            return discard("ヘッダが途中で切れています。");
        }
        if (std::memcmp(header + DiskHeader::Magic, Disk::Magic, sizeof(Disk::Magic)) != 0 ||
            ReadLe<uint64_t>(header + DiskHeader::Reserved) != 0)
        {
            return discard("ヘッダの識別子または予約欄が不正です。");
        }
        const ByteView spirv(header + Disk::HeaderSize, bytes.size() - Disk::HeaderSize);
        if (ReadLe<uint64_t>(header + DiskHeader::SpirvSize) != spirv.size())
        {
            return discard("SPIR-V の大きさが記録と一致しません。");
        }
        if (ReadLe<uint64_t>(header + DiskHeader::KeyHi) != key.Hi || ReadLe<uint64_t>(header + DiskHeader::KeyLo) != key.Lo)
        {
            return discard("ファイル名とヘッダの鍵が一致しません。");
        }
        if (!IsPlausibleSpirv(spirv))
        {
            return discard("SPIR-V の形式が不正です。");
        }
        if (ReadLe<uint64_t>(header + DiskHeader::SpirvFnv) != ComputeFnv1a64(spirv))
        {
            return discard("SPIR-V のハッシュ値が記録と一致しません。");
        }
        outSpirv.assign(spirv.begin(), spirv.end());
        return true;
    }

    bool ShaderDiskCache::Write(const ShaderCacheKey& key, ByteView spirv) const
    {
        VariableArray<uint8_t> bytes;
        if (!IsEnabled() || !IsPlausibleSpirv(spirv) || spirv.size() > bytes.max_size() - Disk::HeaderSize)
        {
            return false;
        }
        bytes.resize(Disk::HeaderSize + spirv.size(), 0);
        uint8_t* header = bytes.data();
        std::memcpy(header + DiskHeader::Magic, Disk::Magic, sizeof(Disk::Magic));
        WriteLe<uint64_t>(header + DiskHeader::SpirvSize, spirv.size());
        WriteLe(header + DiskHeader::SpirvFnv, ComputeFnv1a64(spirv));
        WriteLe(header + DiskHeader::KeyHi, key.Hi);
        WriteLe(header + DiskHeader::KeyLo, key.Lo);
        std::memcpy(header + Disk::HeaderSize, spirv.data(), spirv.size());
        return Platform::WriteFileAtomic(GetEntryPath(key), bytes, false).bSuccess;
    }

    namespace
    {
        // 大きさとハッシュ値が同じ候補だけをバイト単位で比較し、衝突した本体を区別する。
        struct SpirvKey
        {
            ByteView Bytes;
            uint64_t Fnv;

            bool operator<(const SpirvKey& other) const noexcept
            {
                if (Bytes.size() != other.Bytes.size())
                {
                    return Bytes.size() < other.Bytes.size();
                }
                if (Fnv != other.Fnv)
                {
                    return Fnv < other.Fnv;
                }
                return std::memcmp(Bytes.data(), other.Bytes.data(), Bytes.size()) < 0;
            }
        };

        uint64_t PaddingSize(uint64_t end) noexcept
        {
            return (Bundle::SpirvAlignment - end % Bundle::SpirvAlignment) % Bundle::SpirvAlignment;
        }
    } // namespace

    bool BuildShaderBundle(VariableArray<ShaderBundleBuildEntry>& entries, uint64_t toolchainFingerprint,
                           VariableArray<uint8_t>& outBytes, String& outError)
    {
        outBytes.clear();
        outError.clear();
        if (entries.size() > UINT32_MAX)
        {
            outError = "シェーダーの件数が索引の上限を超えています。";
            return false;
        }
        std::sort(entries.begin(), entries.end(), [](const ShaderBundleBuildEntry& left, const ShaderBundleBuildEntry& right)
        {
            return CompareEntries(left.VariantFingerprint, AsBytes(left.Name), right.VariantFingerprint, AsBytes(right.Name)) < 0;
        });

        uint64_t tableSize = 0;
        uint32_t variantCount = 0;
        const ShaderBundleBuildEntry* previous = nullptr;
        for (const auto& entry : entries)
        {
            const ByteView name = AsBytes(entry.Name);
            if (name.empty())
            {
                outError = "シェーダーの項目名が空です。";
                return false;
            }
            if (!previous || previous->VariantFingerprint != entry.VariantFingerprint)
            {
                ++variantCount;
            }
            else if (CompareEntries(previous->VariantFingerprint, AsBytes(previous->Name), entry.VariantFingerprint, name) == 0)
            {
                outError = "同じ変体でシェーダーの項目名が重複しています。" + entry.Name;
                return false;
            }
            if (!IsPlausibleSpirv(entry.Spirv))
            {
                outError = "SPIR-V の形式が不正です。" + entry.Name;
                return false;
            }
            // 名前の相対位置と長さはそれぞれ 32 ビットで記録する。
            if (tableSize > UINT32_MAX || name.size() > UINT32_MAX)
            {
                outError = "項目名の位置または長さが索引の上限を超えています。";
                return false;
            }
            previous = &entry;
            tableSize += name.size();
        }

        // 件数と各名前の位置・長さを制限したので、本体までの位置は 64 ビットに収まる。
        const uint64_t tableOffset = Bundle::HeaderSize + uint64_t(entries.size()) * Bundle::IndexRecordSize;
        const uint64_t tableEnd = tableOffset + tableSize;
        const uint64_t payloadOffset = tableEnd + PaddingSize(tableEnd);
        if (payloadOffset > outBytes.max_size())
        {
            outError = "シェーダーバンドルの大きさが上限を超えています。";
            return false;
        }

        // 予約欄と名前の表の後ろの埋めは 0 のままにする。
        outBytes.resize(static_cast<size_t>(payloadOffset), 0);
        uint8_t* header = outBytes.data();
        std::memcpy(header + Header::Magic, Bundle::Magic, Bundle::MagicSize);
        WriteLe<uint32_t>(header + Header::HeaderSize, Bundle::HeaderSize);
        WriteLe(header + Header::VersionMajor, Bundle::VersionMajor);
        WriteLe(header + Header::VersionMinor, Bundle::VersionMinor);
        WriteLe(header + Header::EndianMarker, Bundle::EndianMarker);
        WriteLe<uint32_t>(header + Header::IndexRecordSize, Bundle::IndexRecordSize);
        WriteLe<uint32_t>(header + Header::EntryCount, static_cast<uint32_t>(entries.size()));
        WriteLe(header + Header::VariantCount, variantCount);
        WriteLe<uint64_t>(header + Header::IndexOffset, Bundle::HeaderSize);
        WriteLe(header + Header::StringTableOffset, tableOffset);
        WriteLe(header + Header::StringTableSize, tableSize);
        WriteLe(header + Header::ToolchainFingerprint, toolchainFingerprint);
        WriteLe(header + Header::PayloadOffset, payloadOffset);

        Container::Map<SpirvKey, uint64_t> offsets;
        size_t recordOffset = Bundle::HeaderSize;
        uint64_t nameOffset = 0;
        for (const auto& entry : entries)
        {
            const SpirvKey key{entry.Spirv, ComputeFnv1a64(entry.Spirv)};
            const auto [it, inserted] = offsets.try_emplace(key, outBytes.size());
            if (inserted)
            {
                if (entry.Spirv.size() > outBytes.max_size() - outBytes.size())
                {
                    outBytes.clear();
                    outError = "シェーダーバンドルの大きさが上限を超えています。";
                    return false;
                }
                // 各本体の大きさは 4 の倍数なので、追加しても次の本体は境界から始まる。
                outBytes.insert(outBytes.end(), entry.Spirv.begin(), entry.Spirv.end());
            }

            // 本体の追加で再確保される場合があるため、書き込み先は追加後に求める。
            uint8_t* record = outBytes.data() + recordOffset;
            WriteLe(record + Record::NameOffset, static_cast<uint32_t>(nameOffset));
            WriteLe(record + Record::NameSize, static_cast<uint32_t>(entry.Name.size()));
            WriteLe(record + Record::KeyHi, entry.Key.Hi);
            WriteLe(record + Record::KeyLo, entry.Key.Lo);
            WriteLe(record + Record::SpirvOffset, it->second);
            WriteLe<uint64_t>(record + Record::SpirvSize, entry.Spirv.size());
            WriteLe(record + Record::SpirvFnv, key.Fnv);
            WriteLe(record + Record::VariantFingerprint, entry.VariantFingerprint);
            std::memcpy(outBytes.data() + tableOffset + nameOffset, entry.Name.data(), entry.Name.size());
            recordOffset += Bundle::IndexRecordSize;
            nameOffset += entry.Name.size();
        }
        WriteLe<uint64_t>(outBytes.data() + Header::FileSize, outBytes.size());
        return true;
    }

    namespace
    {
        // 索引と名前の表は連続し、本体は名前の表の直後の 4 バイト境界から始まる。
        const char* ValidateBundle(ByteView bytes, VariableArray<uint64_t>& variants)
        {
            const uint8_t* header = bytes.data();
            if (bytes.size() < Bundle::HeaderSize || std::memcmp(header + Header::Magic, Bundle::Magic, Bundle::MagicSize) != 0)
            {
                return "シェーダーバンドルのヘッダが短いか、識別子が不正です。";
            }
            if (ReadLe<uint16_t>(header + Header::VersionMajor) != Bundle::VersionMajor ||
                ReadLe<uint16_t>(header + Header::VersionMinor) != Bundle::VersionMinor ||
                ReadLe<uint32_t>(header + Header::EndianMarker) != Bundle::EndianMarker ||
                ReadLe<uint32_t>(header + Header::HeaderSize) != Bundle::HeaderSize ||
                ReadLe<uint32_t>(header + Header::IndexRecordSize) != Bundle::IndexRecordSize)
            {
                return "シェーダーバンドルの版、バイト順、ヘッダまたは索引の記録サイズに対応していません。";
            }
            if (ReadLe<uint64_t>(header + Header::FileSize) != bytes.size())
            {
                return "シェーダーバンドルのファイルサイズが記録と一致しません。";
            }
            if (ReadLe<uint64_t>(header + Header::Reserved0) != 0 || ReadLe<uint64_t>(header + Header::Reserved1) != 0)
            {
                return "シェーダーバンドルのヘッダの予約欄が不正です。";
            }

            const uint32_t count = ReadLe<uint32_t>(header + Header::EntryCount);
            const uint64_t indexOffset = ReadLe<uint64_t>(header + Header::IndexOffset);
            if (indexOffset != Bundle::HeaderSize || count > (bytes.size() - indexOffset) / Bundle::IndexRecordSize)
            {
                return "シェーダーバンドルの索引の範囲が不正です。";
            }
            const uint64_t tableOffset = ReadLe<uint64_t>(header + Header::StringTableOffset);
            const uint64_t tableSize = ReadLe<uint64_t>(header + Header::StringTableSize);
            if (tableOffset != indexOffset + uint64_t(count) * Bundle::IndexRecordSize || tableSize > bytes.size() - tableOffset)
            {
                return "シェーダーバンドルの名前の表の範囲が不正です。";
            }
            const uint64_t tableEnd = tableOffset + tableSize;
            const uint64_t payloadOffset = ReadLe<uint64_t>(header + Header::PayloadOffset);
            if (payloadOffset < tableEnd || payloadOffset > bytes.size() || payloadOffset - tableEnd != PaddingSize(tableEnd))
            {
                return "シェーダーバンドルの本体の開始位置が不正です。";
            }
            for (uint64_t i = tableEnd; i < payloadOffset; ++i)
            {
                if (bytes[i] != 0)
                {
                    return "シェーダーバンドルの名前の表の後ろに 0 以外の値があります。";
                }
            }

            ByteView previous;
            uint64_t nextName = 0;
            uint64_t nextSpirv = payloadOffset;
            const uint8_t* record = header + indexOffset;
            for (uint32_t i = 0; i < count; ++i, record += Bundle::IndexRecordSize)
            {
                const uint32_t nameOffset = ReadLe<uint32_t>(record + Record::NameOffset);
                const uint32_t nameSize = ReadLe<uint32_t>(record + Record::NameSize);
                if (nameOffset != nextName || nameSize == 0 || nameSize > tableSize - nextName)
                {
                    return "シェーダーの項目名の範囲が不正です。";
                }
                const ByteView name(header + tableOffset + nameOffset, nameSize);
                const uint64_t variant = ReadLe<uint64_t>(record + Record::VariantFingerprint);
                if (!variants.empty() && CompareEntries(variants.back(), previous, variant, name) >= 0)
                {
                    return "シェーダーの変体と項目名の組が重複しているか、昇順に並んでいません。";
                }
                if (variants.empty() || variants.back() != variant)
                {
                    variants.push_back(variant);
                }
                previous = name;
                nextName += nameSize;

                const uint64_t spirvOffset = ReadLe<uint64_t>(record + Record::SpirvOffset);
                const uint64_t spirvSize = ReadLe<uint64_t>(record + Record::SpirvSize);
                if (spirvOffset < payloadOffset || spirvOffset > nextSpirv ||
                    spirvOffset % Bundle::SpirvAlignment != 0 || spirvSize % Bundle::SpirvAlignment != 0 ||
                    spirvSize > bytes.size() - spirvOffset)
                {
                    return "シェーダーバンドルの SPIR-V の範囲または大きさが不正です。";
                }
                if (spirvOffset == nextSpirv)
                {
                    nextSpirv += spirvSize;
                }
                else if (spirvSize > nextSpirv - spirvOffset)
                {
                    return "共有する SPIR-V が既に読み込んだ本体の範囲を超えています。";
                }
                if (ReadLe<uint64_t>(record + Record::Reserved) != 0)
                {
                    return "シェーダーバンドルの索引の予約欄が不正です。";
                }
            }
            if (variants.size() != ReadLe<uint32_t>(header + Header::VariantCount))
            {
                return "シェーダーバンドルの変体の数が索引と一致しません。";
            }
            if (nextName != tableSize || nextSpirv != bytes.size())
            {
                return "シェーダーバンドルの名前の表または本体に索引にないデータがあります。";
            }
            return nullptr;
        }
    } // namespace

    bool ShaderBundle::LoadFromFile(const String& path, String& outError)
    {
        VariableArray<uint8_t> bytes;
        const auto result = Platform::ReadFileBytes(path, bytes);
        if (!result.bSuccess)
        {
            m_Bytes.clear();
            m_VariantFingerprints.clear();
            outError = "シェーダーバンドルを読み込めません。「" + path + "」" + result.Message;
            return false;
        }
        return LoadFromBytes(std::move(bytes), outError);
    }

    bool ShaderBundle::LoadFromBytes(VariableArray<uint8_t>&& bytes, String& outError)
    {
        VariableArray<uint64_t> variants;
        if (const char* error = ValidateBundle(bytes, variants))
        {
            m_Bytes.clear();
            m_VariantFingerprints.clear();
            outError = error;
            return false;
        }
        m_Bytes = std::move(bytes);
        m_VariantFingerprints = std::move(variants);
        outError.clear();
        return true;
    }

    bool ShaderBundle::IsLoaded() const noexcept
    {
        return !m_Bytes.empty();
    }

    uint32_t ShaderBundle::GetEntryCount() const noexcept
    {
        return IsLoaded() ? ReadLe<uint32_t>(m_Bytes.data() + Header::EntryCount) : 0;
    }

    uint64_t ShaderBundle::GetToolchainFingerprint() const noexcept
    {
        return IsLoaded() ? ReadLe<uint64_t>(m_Bytes.data() + Header::ToolchainFingerprint) : 0;
    }

    uint32_t ShaderBundle::GetVariantCount() const noexcept
    {
        return static_cast<uint32_t>(m_VariantFingerprints.size());
    }

    bool ShaderBundle::HasVariant(uint64_t variantFingerprint) const noexcept
    {
        return std::binary_search(m_VariantFingerprints.begin(), m_VariantFingerprints.end(), variantFingerprint);
    }

    Container::Span<const uint64_t> ShaderBundle::GetVariantFingerprints() const noexcept
    {
        return m_VariantFingerprints;
    }

    ShaderBundleLookup ShaderBundle::Find(uint64_t variantFingerprint, const String& name, ByteView& outSpirv, ShaderCacheKey* outKey) const
    {
        outSpirv = {};
        if (outKey)
        {
            *outKey = {};
        }
        if (!IsLoaded())
        {
            return ShaderBundleLookup::NotFound;
        }

        const uint8_t* header = m_Bytes.data();
        const uint8_t* index = header + Bundle::HeaderSize;
        const uint8_t* table = header + ReadLe<uint64_t>(header + Header::StringTableOffset);
        const ByteView target = AsBytes(name);
        uint32_t first = 0;
        uint32_t last = GetEntryCount();
        while (first < last)
        {
            const uint32_t middle = first + (last - first) / 2;
            const uint8_t* record = index + middle * Bundle::IndexRecordSize;
            const ByteView candidate(table + ReadLe<uint32_t>(record + Record::NameOffset), ReadLe<uint32_t>(record + Record::NameSize));
            const int order = CompareEntries(ReadLe<uint64_t>(record + Record::VariantFingerprint), candidate, variantFingerprint, target);
            if (order < 0)
            {
                first = middle + 1;
            }
            else if (order > 0)
            {
                last = middle;
            }
            else
            {
                // 本体は要求されたときだけ検査し、破損があっても他の項目は利用できるようにする。
                const ByteView spirv(header + ReadLe<uint64_t>(record + Record::SpirvOffset),
                                     static_cast<size_t>(ReadLe<uint64_t>(record + Record::SpirvSize)));
                if (!IsPlausibleSpirv(spirv) || ComputeFnv1a64(spirv) != ReadLe<uint64_t>(record + Record::SpirvFnv))
                {
                    return ShaderBundleLookup::Corrupt;
                }
                outSpirv = spirv;
                if (outKey)
                {
                    outKey->Hi = ReadLe<uint64_t>(record + Record::KeyHi);
                    outKey->Lo = ReadLe<uint64_t>(record + Record::KeyLo);
                }
                return ShaderBundleLookup::Found;
            }
        }
        return ShaderBundleLookup::NotFound;
    }
} // namespace NorvesLib::Core::Rendering
