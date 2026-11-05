#include "Asset/PackageIndex.h"
#include "FileStream/Package.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using NorvesLib::Core::Asset::AssetPackageFourCC;
using NorvesLib::Core::Asset::ComputeAssetPackagePayloadHash;
using NorvesLib::Core::Asset::MakeAssetPackageFourCC;
using NorvesLib::Core::Asset::PackageIndex;
using NorvesLib::Core::Asset::PackageIndexBuildStatus;
using NorvesLib::Core::Asset::PackageIndexEntry;
using NorvesLib::Core::Container::AnsiStringView;
using NorvesLib::Core::Container::Span;
using NorvesLib::FileStream::Package;
using NorvesLib::FileStream::PackageEntry;
using namespace NorvesLib::Core::Asset::AssetPackageFormatV1;

namespace
{
    struct FixtureEntry
    {
        std::string Name;
        AssetPackageFourCC Type;
        std::vector<uint8_t> Payload;
    };

    size_t AlignUp(size_t value, size_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    void WriteLe16(std::vector<uint8_t>& bytes, size_t offset, uint16_t value)
    {
        bytes[offset] = static_cast<uint8_t>(value);
        bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
    }

    void WriteLe32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value)
    {
        for (size_t index = 0; index < 4; ++index)
        {
            bytes[offset + index] = static_cast<uint8_t>(value >> (index * 8));
        }
    }

    void WriteLe64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value)
    {
        for (size_t index = 0; index < 8; ++index)
        {
            bytes[offset + index] = static_cast<uint8_t>(value >> (index * 8));
        }
    }

    std::vector<uint8_t> BuildPackage(const std::vector<FixtureEntry>& entries, size_t& outPrefixSize)
    {
        constexpr size_t alignment = 16;
        const size_t entryTableOffset = HeaderSize;
        const size_t entryTableSize = entries.size() * EntryRecordSize;
        const size_t nameTableOffset = AlignUp(entryTableOffset + entryTableSize, alignment);
        size_t nameTableSize = 0;
        for (const FixtureEntry& entry : entries)
        {
            nameTableSize += entry.Name.size();
        }

        outPrefixSize = AlignUp(nameTableOffset + nameTableSize, alignment);
        size_t packageSize = outPrefixSize;
        for (const FixtureEntry& entry : entries)
        {
            packageSize = AlignUp(packageSize, alignment) + entry.Payload.size();
        }

        std::vector<uint8_t> bytes(packageSize, 0);
        std::memcpy(bytes.data(), Magic, MagicSize);
        WriteLe32(bytes, HeaderOffset::HeaderSize, HeaderSize);
        WriteLe16(bytes, HeaderOffset::VersionMajor, VersionMajor);
        WriteLe16(bytes, HeaderOffset::VersionMinor, VersionMinor);
        WriteLe32(bytes, HeaderOffset::EndianMarker, EndianMarker);
        WriteLe32(bytes, HeaderOffset::EntryRecordSize, EntryRecordSize);
        WriteLe64(bytes, HeaderOffset::PackageSize, packageSize);
        WriteLe32(bytes, HeaderOffset::EntryCount, static_cast<uint32_t>(entries.size()));
        WriteLe64(bytes, HeaderOffset::EntryTableOffset, entryTableOffset);
        WriteLe64(bytes, HeaderOffset::EntryTableSize, entryTableSize);
        WriteLe64(bytes, HeaderOffset::NameTableOffset, nameTableOffset);
        WriteLe64(bytes, HeaderOffset::NameTableSize, nameTableSize);
        WriteLe64(bytes, HeaderOffset::BlobDataOffset, outPrefixSize);
        WriteLe32(bytes, HeaderOffset::Alignment, alignment);

        size_t nameCursor = nameTableOffset;
        size_t dataCursor = outPrefixSize;
        for (size_t index = 0; index < entries.size(); ++index)
        {
            const FixtureEntry& entry = entries[index];
            const size_t recordOffset = entryTableOffset + index * EntryRecordSize;
            std::memcpy(bytes.data() + nameCursor, entry.Name.data(), entry.Name.size());
            dataCursor = AlignUp(dataCursor, alignment);
            if (!entry.Payload.empty())
            {
                std::memcpy(bytes.data() + dataCursor, entry.Payload.data(), entry.Payload.size());
            }

            WriteLe64(bytes, recordOffset + EntryOffset::NameOffset, nameCursor);
            WriteLe32(bytes, recordOffset + EntryOffset::NameSize, static_cast<uint32_t>(entry.Name.size()));
            WriteLe32(bytes, recordOffset + EntryOffset::Type, entry.Type);
            WriteLe64(bytes, recordOffset + EntryOffset::DataOffset, dataCursor);
            WriteLe64(bytes, recordOffset + EntryOffset::StoredSize, entry.Payload.size());
            WriteLe64(bytes, recordOffset + EntryOffset::UncompressedSize, entry.Payload.size());
            WriteLe64(bytes, recordOffset + EntryOffset::PayloadHash,
                      ComputeAssetPackagePayloadHash(entry.Payload.data(), entry.Payload.size()));
            nameCursor += entry.Name.size();
            dataCursor += entry.Payload.size();
        }
        return bytes;
    }

    void CheckSameEntry(const PackageIndexEntry& actual, const PackageEntry& expected)
    {
        assert(actual.Name == expected.Name);
        assert(actual.Type == expected.Type);
        assert(actual.Compression == expected.Compression);
        assert(actual.DataOffset == expected.DataOffset);
        assert(actual.StoredSize == expected.StoredSize);
        assert(actual.UncompressedSize == expected.UncompressedSize);
        assert(actual.PayloadHash == expected.PayloadHash);
    }
} // namespace

int main()
{
    std::cout << "PackageIndexTest start\n";
    const AssetPackageFourCC texture = MakeAssetPackageFourCC('T', 'e', 'x', '0');
    const AssetPackageFourCC model = MakeAssetPackageFourCC('M', 'o', 'd', '0');
    const std::vector<FixtureEntry> entries = {
        {"shared", texture, {1, 2, 3}},
        {"shared", model, {4, 5, 6, 7, 8}},
        {"textures/image-5.nvtex", texture, {9}},
        {"empty.bin", model, {}}
    };
    size_t prefixSize = 0;
    const std::vector<uint8_t> bytes = BuildPackage(entries, prefixSize);
    const std::vector<uint8_t> prefix(bytes.begin(), bytes.begin() + prefixSize);
    assert(prefix.size() == prefixSize && prefixSize < bytes.size());
    assert(PackageIndex::GetRequiredPrefixSize(Span<const uint8_t>(bytes.data(), HeaderSize)) == prefixSize);

    Package package;
    assert(package.LoadFromMemory(Span<const uint8_t>(bytes.data(), bytes.size())));
    PackageIndex index;
    assert(PackageIndex::Build(Span<const uint8_t>(prefix.data(), prefix.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::Success);
    assert(index.GetEntryCount() == entries.size());
    assert(index.GetEntryCount() == package.GetEntryCount());
    for (size_t i = 0; i < entries.size(); ++i)
    {
        PackageEntry expected;
        assert(package.GetEntry(i, expected));
        const PackageIndexEntry* ordered = index.GetEntry(i);
        assert(ordered != nullptr);
        CheckSameEntry(*ordered, expected);
        PackageIndexEntry found;
        assert(index.Find(AnsiStringView(entries[i].Name.data(), entries[i].Name.size()), entries[i].Type, found));
        CheckSameEntry(found, expected);
    }
    assert(index.GetEntry(entries.size()) == nullptr);
    PackageIndexEntry missing;
    assert(!index.Find("missing", texture, missing));
    assert(!index.Find(AnsiStringView{}, texture, missing));
    assert(!index.Find("empty.bin", texture, missing));
    PackageIndex copy = index;
    index = PackageIndex{};
    assert(copy.Find("shared", model, missing));
    assert(copy.GetEntryCount() == entries.size());

    std::vector<uint8_t> damagedPayload = bytes;
    damagedPayload[prefixSize] ^= 0xff;
    assert(PackageIndex::Build(Span<const uint8_t>(damagedPayload.data(), prefixSize), damagedPayload.size(), index) ==
           PackageIndexBuildStatus::Success);

    assert(PackageIndex::GetRequiredPrefixSize(Span<const uint8_t>(prefix.data(), HeaderSize - 1)) == 0);
    assert(PackageIndex::Build(Span<const uint8_t>(prefix.data(), HeaderSize - 1), bytes.size(), index) ==
           PackageIndexBuildStatus::PrefixTooShort);
    assert(PackageIndex::Build(Span<const uint8_t>(prefix.data(), prefixSize - 1), bytes.size(), index) ==
           PackageIndexBuildStatus::PrefixTooShort);
    assert(PackageIndex::Build(Span<const uint8_t>(prefix.data(), prefix.size()), bytes.size() - 1, index) ==
           PackageIndexBuildStatus::InvalidHeader);
    assert(index.GetEntryCount() == entries.size());

    std::vector<uint8_t> invalid = prefix;
    invalid[HeaderOffset::Magic] = 'X';
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), MagicSize), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidHeader);
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), invalid.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidHeader);
    invalid = prefix;
    WriteLe64(invalid, HeaderOffset::EntryTableSize, entries.size() * EntryRecordSize - 1);
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), invalid.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidTable);
    invalid = prefix;
    WriteLe64(invalid, HeaderSize + EntryOffset::NameOffset, prefixSize);
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), invalid.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidTable);
    invalid = prefix;
    WriteLe64(invalid, HeaderSize + EntryOffset::StoredSize, ~uint64_t{0});
    WriteLe64(invalid, HeaderSize + EntryOffset::UncompressedSize, ~uint64_t{0});
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), invalid.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidTable);
    invalid = prefix;
    WriteLe64(invalid, HeaderSize + EntryOffset::DataOffset, prefixSize + 1);
    assert(PackageIndex::Build(Span<const uint8_t>(invalid.data(), invalid.size()), bytes.size(), index) ==
           PackageIndexBuildStatus::InvalidTable);

    size_t duplicatePrefixSize = 0;
    const std::vector<uint8_t> duplicate = BuildPackage({
        {"same", texture, {1}}, {"same", texture, {2}}
    }, duplicatePrefixSize);
    assert(PackageIndex::Build(Span<const uint8_t>(duplicate.data(), duplicatePrefixSize), duplicate.size(), index) ==
           PackageIndexBuildStatus::DuplicateEntry);
    assert(index.GetEntryCount() == entries.size());

    std::cout << "PackageIndexTest passed\n";
    return 0;
}
