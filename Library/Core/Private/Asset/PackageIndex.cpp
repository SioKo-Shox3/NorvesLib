#include "Asset/PackageIndex.h"

#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace AssetPackageFormatV1;

        struct HeaderFields
        {
            uint16_t MinorVersion = 0;
            uint64_t PackageSize = 0;
            uint32_t EntryCount = 0;
            uint64_t EntryTableOffset = 0;
            uint64_t EntryTableSize = 0;
            uint64_t NameTableOffset = 0;
            uint64_t NameTableSize = 0;
            uint64_t BlobDataOffset = 0;
            uint32_t Alignment = 0;
        };

        uint16_t ReadLe16(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint16_t>(data[offset]) |
                   static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1]) << 8);
        }

        uint32_t ReadLe32(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint32_t>(data[offset]) |
                   (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) |
                   (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        uint64_t ReadLe64(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint64_t>(ReadLe32(data, offset)) |
                   (static_cast<uint64_t>(ReadLe32(data, offset + 4)) << 32);
        }

        bool IsWithin(uint64_t offset, uint64_t size, uint64_t limit) noexcept
        {
            return offset <= limit && size <= limit - offset;
        }

        bool IsAligned(uint64_t value, uint32_t alignment) noexcept
        {
            return alignment != 0 && value % alignment == 0;
        }

        bool IsValidEntrySize(uint16_t minorVersion, AssetPackageCompression compression,
                              uint64_t storedSize, uint64_t uncompressedSize) noexcept
        {
            if (uncompressedSize > SIZE_MAX)
            {
                return false;
            }
            if (compression == AssetPackageCompression::None)
            {
                return storedSize == uncompressedSize;
            }
            if (minorVersion != VersionMinorCompressed || compression != AssetPackageCompression::Zstd)
            {
                return false;
            }

            // 表を読まず、最大のチャンクで分けても必要な件数が表に収まるかを調べる。
            using namespace AssetPackageZstdFormat;
            const uint64_t minimumChunkCount = uncompressedSize == 0 ? 0 : 1 + (uncompressedSize - 1) / MaximumChunkSize;
            return minimumChunkCount <= UINT32_MAX &&
                   storedSize >= TableHeaderSize + minimumChunkCount * ChunkRecordSize;
        }

        PackageIndexBuildStatus ParseHeader(Container::Span<const uint8_t> bytes, HeaderFields& out) noexcept
        {
            if (bytes.size() < MagicSize)
            {
                return PackageIndexBuildStatus::PrefixTooShort;
            }
            if (bytes.data() == nullptr || std::memcmp(bytes.data(), Magic, MagicSize) != 0)
            {
                return PackageIndexBuildStatus::InvalidHeader;
            }
            if (bytes.size() < HeaderSize)
            {
                return PackageIndexBuildStatus::PrefixTooShort;
            }

            const uint8_t* data = bytes.data();
            HeaderFields header;
            header.MinorVersion = ReadLe16(data, HeaderOffset::VersionMinor);
            header.PackageSize = ReadLe64(data, HeaderOffset::PackageSize);
            header.EntryCount = ReadLe32(data, HeaderOffset::EntryCount);
            header.EntryTableOffset = ReadLe64(data, HeaderOffset::EntryTableOffset);
            header.EntryTableSize = ReadLe64(data, HeaderOffset::EntryTableSize);
            header.NameTableOffset = ReadLe64(data, HeaderOffset::NameTableOffset);
            header.NameTableSize = ReadLe64(data, HeaderOffset::NameTableSize);
            header.BlobDataOffset = ReadLe64(data, HeaderOffset::BlobDataOffset);
            header.Alignment = ReadLe32(data, HeaderOffset::Alignment);

            if (ReadLe32(data, HeaderOffset::HeaderSize) != HeaderSize ||
                ReadLe16(data, HeaderOffset::VersionMajor) != VersionMajor ||
                (header.MinorVersion != VersionMinor && header.MinorVersion != VersionMinorCompressed) ||
                ReadLe32(data, HeaderOffset::EndianMarker) != EndianMarker ||
                ReadLe32(data, HeaderOffset::EntryRecordSize) != EntryRecordSize ||
                ReadLe32(data, HeaderOffset::Flags) != 0 ||
                ReadLe32(data, HeaderOffset::Reserved0) != 0 ||
                ReadLe64(data, HeaderOffset::Reserved1) != 0 ||
                header.Alignment < MinimumAlignment ||
                (header.Alignment & (header.Alignment - 1)) != 0)
            {
                return PackageIndexBuildStatus::InvalidHeader;
            }

            const uint64_t expectedEntryTableSize = static_cast<uint64_t>(header.EntryCount) * EntryRecordSize;
            if (header.EntryTableSize != expectedEntryTableSize ||
                !IsWithin(header.EntryTableOffset, header.EntryTableSize, header.PackageSize) ||
                !IsWithin(header.NameTableOffset, header.NameTableSize, header.PackageSize) ||
                !IsWithin(header.BlobDataOffset, 0, header.PackageSize) ||
                !IsAligned(header.EntryTableOffset, header.Alignment) ||
                !IsAligned(header.NameTableOffset, header.Alignment) ||
                !IsAligned(header.BlobDataOffset, header.Alignment) ||
                header.EntryTableOffset < HeaderSize ||
                header.EntryTableOffset + header.EntryTableSize > header.NameTableOffset ||
                header.NameTableOffset + header.NameTableSize > header.BlobDataOffset)
            {
                return PackageIndexBuildStatus::InvalidTable;
            }

            out = header;
            return PackageIndexBuildStatus::Success;
        }

        uint64_t HashKey(Container::AnsiStringView name, AssetPackageFourCC type) noexcept
        {
            uint64_t hash = Fnv1a64OffsetBasis;
            for (char character : name)
            {
                hash ^= static_cast<uint8_t>(character);
                hash *= Fnv1a64Prime;
            }
            for (uint32_t shift = 0; shift < 32; shift += 8)
            {
                hash ^= static_cast<uint8_t>(type >> shift);
                hash *= Fnv1a64Prime;
            }
            return hash;
        }
    } // namespace

    uint64_t PackageIndex::GetRequiredPrefixSize(Container::Span<const uint8_t> headerBytes) noexcept
    {
        HeaderFields header;
        if (ParseHeader(headerBytes, header) != PackageIndexBuildStatus::Success)
        {
            return 0;
        }
        return header.BlobDataOffset;
    }

    PackageIndexBuildStatus PackageIndex::Build(Container::Span<const uint8_t> prefixBytes,
                                                uint64_t packageFileSize,
                                                PackageIndex& out)
    {
        HeaderFields header;
        const PackageIndexBuildStatus headerStatus = ParseHeader(prefixBytes, header);
        if (headerStatus != PackageIndexBuildStatus::Success)
        {
            return headerStatus;
        }
        if (header.PackageSize != packageFileSize)
        {
            return PackageIndexBuildStatus::InvalidHeader;
        }
        if (header.BlobDataOffset > prefixBytes.size())
        {
            return PackageIndexBuildStatus::PrefixTooShort;
        }
        if (header.EntryCount > (std::numeric_limits<size_t>::max() - 1) / 2)
        {
            return PackageIndexBuildStatus::InvalidTable;
        }

        PackageIndex result;
        result.m_Entries.reserve(header.EntryCount);
        if (header.EntryCount != 0)
        {
            result.m_Buckets.resize(static_cast<size_t>(header.EntryCount) * 2 + 1);
        }

        const uint8_t* data = prefixBytes.data();
        const size_t entryTableOffset = static_cast<size_t>(header.EntryTableOffset);
        for (uint32_t entryIndex = 0; entryIndex < header.EntryCount; ++entryIndex)
        {
            const size_t recordOffset = entryTableOffset + static_cast<size_t>(entryIndex) * EntryRecordSize;
            const uint64_t nameOffset = ReadLe64(data, recordOffset + EntryOffset::NameOffset);
            const uint32_t nameSize = ReadLe32(data, recordOffset + EntryOffset::NameSize);
            const AssetPackageFourCC type = ReadLe32(data, recordOffset + EntryOffset::Type);
            const auto compression = static_cast<AssetPackageCompression>(ReadLe32(data, recordOffset + EntryOffset::Compression));
            const uint64_t dataOffset = ReadLe64(data, recordOffset + EntryOffset::DataOffset);
            const uint64_t storedSize = ReadLe64(data, recordOffset + EntryOffset::StoredSize);
            const uint64_t uncompressedSize = ReadLe64(data, recordOffset + EntryOffset::UncompressedSize);

            if (nameSize == 0 ||
                !IsValidEntrySize(header.MinorVersion, compression, storedSize, uncompressedSize) ||
                ReadLe32(data, recordOffset + EntryOffset::Flags) != 0 ||
                ReadLe64(data, recordOffset + EntryOffset::Reserved0) != 0 ||
                !IsAligned(dataOffset, header.Alignment) ||
                !IsWithin(dataOffset, storedSize, packageFileSize) ||
                dataOffset < header.BlobDataOffset ||
                nameOffset < header.NameTableOffset ||
                !IsWithin(nameOffset - header.NameTableOffset, nameSize, header.NameTableSize))
            {
                return PackageIndexBuildStatus::InvalidTable;
            }

            const char* nameData = reinterpret_cast<const char*>(data + static_cast<size_t>(nameOffset));
            if (std::memchr(nameData, 0, nameSize) != nullptr)
            {
                return PackageIndexBuildStatus::InvalidTable;
            }

            const Container::AnsiStringView name(nameData, nameSize);
            const uint64_t hash = HashKey(name, type);
            size_t bucketIndex = static_cast<size_t>(hash % result.m_Buckets.size());
            while (result.m_Buckets[bucketIndex].EntryIndexPlusOne != 0)
            {
                const Bucket& bucket = result.m_Buckets[bucketIndex];
                const PackageIndexEntry& existing = result.m_Entries[bucket.EntryIndexPlusOne - 1];
                if (bucket.Hash == hash && existing.Type == type &&
                    Container::AnsiStringView(existing.Name) == name)
                {
                    return PackageIndexBuildStatus::DuplicateEntry;
                }
                bucketIndex = (bucketIndex + 1) % result.m_Buckets.size();
            }

            PackageIndexEntry entry;
            entry.Name = Container::AnsiString(name);
            entry.Type = type;
            entry.Compression = compression;
            entry.DataOffset = dataOffset;
            entry.StoredSize = storedSize;
            entry.UncompressedSize = uncompressedSize;
            entry.PayloadHash = ReadLe64(data, recordOffset + EntryOffset::PayloadHash);
            result.m_Entries.push_back(std::move(entry));
            result.m_Buckets[bucketIndex] = {hash, result.m_Entries.size()};
        }

        out = std::move(result);
        return PackageIndexBuildStatus::Success;
    }

    bool PackageIndex::Find(Container::AnsiStringView name, AssetPackageFourCC type, PackageIndexEntry& out) const
    {
        if (name.empty() || m_Buckets.empty())
        {
            return false;
        }

        const uint64_t hash = HashKey(name, type);
        size_t bucketIndex = static_cast<size_t>(hash % m_Buckets.size());
        while (m_Buckets[bucketIndex].EntryIndexPlusOne != 0)
        {
            const Bucket& bucket = m_Buckets[bucketIndex];
            const PackageIndexEntry& entry = m_Entries[bucket.EntryIndexPlusOne - 1];
            if (bucket.Hash == hash && entry.Type == type && Container::AnsiStringView(entry.Name) == name)
            {
                out = entry;
                return true;
            }
            bucketIndex = (bucketIndex + 1) % m_Buckets.size();
        }
        return false;
    }

    size_t PackageIndex::GetEntryCount() const noexcept
    {
        return m_Entries.size();
    }

    const PackageIndexEntry* PackageIndex::GetEntry(size_t index) const noexcept
    {
        return index < m_Entries.size() ? &m_Entries[index] : nullptr;
    }
} // namespace NorvesLib::Core::Asset
