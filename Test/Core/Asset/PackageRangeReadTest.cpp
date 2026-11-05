#include "Asset/AssetBlob.h"
#include "Asset/CookedTextureFormat.h"
#include "Asset/PackageIndex.h"
#include "Asset/PackageSource.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#undef assert
#define assert(expression)                                                                                       \
    do                                                                                                           \
    {                                                                                                            \
        if (!(expression))                                                                                       \
        {                                                                                                        \
            std::cerr << "Assertion failed: " << #expression << " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                                                        \
        }                                                                                                        \
    } while (false)

using namespace NorvesLib::Core::Asset;
using NorvesLib::Core::Container::AnsiString;
using NorvesLib::Core::Container::Span;
namespace PackageFormat = NorvesLib::Core::Asset::AssetPackageFormatV1;
namespace TextureFormat = NorvesLib::Core::Asset::CookedTextureFormatV0;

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
        for (size_t i = 0; i < 2; ++i)
        {
            bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
        }
    }

    void WriteLe32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value)
    {
        for (size_t i = 0; i < 4; ++i)
        {
            bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
        }
    }

    void WriteLe64(std::vector<uint8_t>& bytes, size_t offset, uint64_t value)
    {
        for (size_t i = 0; i < 8; ++i)
        {
            bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
        }
    }

    std::vector<uint8_t> BuildTexture()
    {
        constexpr uint32_t mipCount = 3;
        constexpr size_t payloadOffset = TextureFormat::HeaderSize + mipCount * TextureFormat::MipRecordSize;
        constexpr size_t payloadSize = 4 * 4 * 4 + 2 * 2 * 4 + 4;
        std::vector<uint8_t> bytes(payloadOffset + payloadSize, 0);
        std::memcpy(bytes.data(), TextureFormat::Magic, TextureFormat::MagicSize);
        WriteLe32(bytes, TextureFormat::HeaderOffset::HeaderSize, TextureFormat::HeaderSize);
        WriteLe16(bytes, TextureFormat::HeaderOffset::VersionMajor, TextureFormat::VersionMajor);
        WriteLe16(bytes, TextureFormat::HeaderOffset::VersionMinor, TextureFormat::VersionMinor);
        WriteLe32(bytes, TextureFormat::HeaderOffset::EndianMarker, TextureFormat::EndianMarker);
        WriteLe32(bytes, TextureFormat::HeaderOffset::MipRecordSize, TextureFormat::MipRecordSize);
        WriteLe64(bytes, TextureFormat::HeaderOffset::FileSize, bytes.size());
        WriteLe64(bytes, TextureFormat::HeaderOffset::MipTableOffset, TextureFormat::HeaderSize);
        WriteLe64(bytes, TextureFormat::HeaderOffset::MipTableSize, mipCount * TextureFormat::MipRecordSize);
        WriteLe64(bytes, TextureFormat::HeaderOffset::PayloadOffset, payloadOffset);
        WriteLe64(bytes, TextureFormat::HeaderOffset::PayloadSize, payloadSize);
        WriteLe32(bytes, TextureFormat::HeaderOffset::Width, 4);
        WriteLe32(bytes, TextureFormat::HeaderOffset::Height, 4);
        WriteLe32(bytes, TextureFormat::HeaderOffset::LayerCount, 1);
        WriteLe32(bytes, TextureFormat::HeaderOffset::MipCount, mipCount);
        WriteLe32(bytes, TextureFormat::HeaderOffset::PixelFormat, TextureFormat::PixelFormatRGBA8UNorm);
        WriteLe32(bytes, TextureFormat::HeaderOffset::ColorSpace, TextureFormat::ColorSpaceLinear);

        size_t cursor = payloadOffset;
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const uint32_t dimension = 4u >> mip;
            const size_t mipSize = dimension * dimension * 4;
            const size_t record = TextureFormat::HeaderSize + mip * TextureFormat::MipRecordSize;
            WriteLe64(bytes, record + TextureFormat::MipRecordOffset::DataOffset, cursor);
            WriteLe64(bytes, record + TextureFormat::MipRecordOffset::DataSize, mipSize);
            WriteLe32(bytes, record + TextureFormat::MipRecordOffset::Width, dimension);
            WriteLe32(bytes, record + TextureFormat::MipRecordOffset::Height, dimension);
            for (size_t i = 0; i < mipSize; ++i)
            {
                bytes[cursor + i] = static_cast<uint8_t>(mip * 71 + i * 13);
            }
            cursor += mipSize;
        }
        WriteLe64(bytes, TextureFormat::HeaderOffset::PayloadHash,
                  ComputeCookedTexturePayloadHash(bytes.data() + payloadOffset, payloadSize));
        return bytes;
    }

    std::vector<uint8_t> BuildPackage(const std::vector<FixtureEntry>& entries)
    {
        constexpr size_t alignment = 4096;
        constexpr size_t entryTableOffset = alignment;
        const size_t entryTableSize = entries.size() * PackageFormat::EntryRecordSize;
        const size_t nameTableOffset = AlignUp(entryTableOffset + entryTableSize, alignment);
        size_t nameTableSize = 0;
        for (const auto& entry : entries)
        {
            nameTableSize += entry.Name.size();
        }
        const size_t blobDataOffset = AlignUp(nameTableOffset + nameTableSize, alignment);
        size_t packageSize = blobDataOffset;
        for (const auto& entry : entries)
        {
            packageSize = AlignUp(packageSize, alignment) + entry.Payload.size();
        }

        std::vector<uint8_t> bytes(packageSize, 0);
        std::memcpy(bytes.data(), PackageFormat::Magic, PackageFormat::MagicSize);
        WriteLe32(bytes, PackageFormat::HeaderOffset::HeaderSize, PackageFormat::HeaderSize);
        WriteLe16(bytes, PackageFormat::HeaderOffset::VersionMajor, PackageFormat::VersionMajor);
        WriteLe16(bytes, PackageFormat::HeaderOffset::VersionMinor, PackageFormat::VersionMinor);
        WriteLe32(bytes, PackageFormat::HeaderOffset::EndianMarker, PackageFormat::EndianMarker);
        WriteLe32(bytes, PackageFormat::HeaderOffset::EntryRecordSize, PackageFormat::EntryRecordSize);
        WriteLe64(bytes, PackageFormat::HeaderOffset::PackageSize, packageSize);
        WriteLe32(bytes, PackageFormat::HeaderOffset::EntryCount, static_cast<uint32_t>(entries.size()));
        WriteLe64(bytes, PackageFormat::HeaderOffset::EntryTableOffset, entryTableOffset);
        WriteLe64(bytes, PackageFormat::HeaderOffset::EntryTableSize, entryTableSize);
        WriteLe64(bytes, PackageFormat::HeaderOffset::NameTableOffset, nameTableOffset);
        WriteLe64(bytes, PackageFormat::HeaderOffset::NameTableSize, nameTableSize);
        WriteLe64(bytes, PackageFormat::HeaderOffset::BlobDataOffset, blobDataOffset);
        WriteLe32(bytes, PackageFormat::HeaderOffset::Alignment, alignment);

        size_t nameCursor = nameTableOffset;
        size_t dataCursor = blobDataOffset;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const FixtureEntry& entry = entries[i];
            const size_t record = entryTableOffset + i * PackageFormat::EntryRecordSize;
            dataCursor = AlignUp(dataCursor, alignment);
            std::memcpy(bytes.data() + nameCursor, entry.Name.data(), entry.Name.size());
            std::memcpy(bytes.data() + dataCursor, entry.Payload.data(), entry.Payload.size());
            WriteLe64(bytes, record + PackageFormat::EntryOffset::NameOffset, nameCursor);
            WriteLe32(bytes, record + PackageFormat::EntryOffset::NameSize, static_cast<uint32_t>(entry.Name.size()));
            WriteLe32(bytes, record + PackageFormat::EntryOffset::Type, entry.Type);
            WriteLe64(bytes, record + PackageFormat::EntryOffset::DataOffset, dataCursor);
            WriteLe64(bytes, record + PackageFormat::EntryOffset::StoredSize, entry.Payload.size());
            WriteLe64(bytes, record + PackageFormat::EntryOffset::UncompressedSize, entry.Payload.size());
            WriteLe64(bytes, record + PackageFormat::EntryOffset::PayloadHash,
                      ComputeAssetPackagePayloadHash(entry.Payload.data(), entry.Payload.size()));
            nameCursor += entry.Name.size();
            dataCursor += entry.Payload.size();
        }
        return bytes;
    }
} // namespace

int main()
{
    std::cout << "PackageRangeReadTest start\n";
    const AssetPackageFourCC rawType = MakeAssetPackageFourCC('R', 'a', 'w', ' ');
    const AssetPackageFourCC textureType = MakeAssetPackageFourCC('T', 'e', 'x', '0');
    std::vector<FixtureEntry> entries;
    const std::array<size_t, 4> sizes = {1048579, 786449, 917509, 1114127};
    for (size_t i = 0; i < sizes.size(); ++i)
    {
        FixtureEntry entry{"entry" + std::to_string(i), rawType, std::vector<uint8_t>(sizes[i])};
        for (size_t j = 0; j < entry.Payload.size(); ++j)
        {
            entry.Payload[j] = static_cast<uint8_t>((j * 37 + (j >> 8) + i * 59) & 0xff);
        }
        entries.push_back(std::move(entry));
    }
    entries.push_back({"texture.nvtex", textureType, BuildTexture()});
    const auto textureBlob = AssetBlob::CopyBytes(Span<const uint8_t>(entries.back().Payload.data(), entries.back().Payload.size()));
    const CookedTextureParseResult parsed = ParseCookedTexture(textureBlob);
    assert(parsed.Succeeded());
    assert(parsed.Texture.Mips.size() >= 2);

    const auto expected = BuildPackage(entries);
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("NorvesLibPackageRangeRead_" + std::to_string(now));
    assert(std::filesystem::create_directory(root));
    const std::filesystem::path path = root / L"範囲.nvpkg";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output.is_open());
        output.write(reinterpret_cast<const char*>(expected.data()), static_cast<std::streamsize>(expected.size()));
        assert(output.good());
    }
    const std::u8string utf8Path = path.u8string();
    const AnsiString resolvedPath(reinterpret_cast<const char*>(utf8Path.c_str()));
    PackageSourceOpenStatus status;
    auto source = FilePackageSource::Open(resolvedPath, status);
    assert(source && status == PackageSourceOpenStatus::Success);
    assert(source->GetSize() == expected.size());

    std::array<uint8_t, PackageFormat::HeaderSize> header{};
    assert(source->ReadRange(0, header.size(), header.data()));
    const uint64_t prefixSize = PackageIndex::GetRequiredPrefixSize(Span<const uint8_t>(header.data(), header.size()));
    assert(prefixSize > 0 && prefixSize < expected.size());
    std::vector<uint8_t> prefix(static_cast<size_t>(prefixSize));
    assert(source->ReadRange(0, prefix.size(), prefix.data()));
    PackageIndex index;
    assert(PackageIndex::Build(Span<const uint8_t>(prefix.data(), prefix.size()), source->GetSize(), index) ==
           PackageIndexBuildStatus::Success);
    assert(index.GetEntryCount() == entries.size());

    uint8_t* writable = nullptr;
    AssetBlob allocated = AssetBlob::AllocateUninitialized(entries[0].Payload.size(), writable, resolvedPath);
    assert(allocated.IsValid() && writable != nullptr);
    const PackageIndexEntry* first = index.GetEntry(0);
    assert(first != nullptr && source->ReadRange(first->DataOffset, entries[0].Payload.size(), writable));
    assert(std::memcmp(allocated.GetData(), entries[0].Payload.data(), entries[0].Payload.size()) == 0);

    const AssetBlob memoryBlob = AssetBlob::CopyBytes(Span<const uint8_t>(expected.data(), expected.size()));
    const MemoryPackageSource memory(memoryBlob);
    std::array<uint8_t, 113> memoryBytes{};
    assert(memory.ReadRange(first->DataOffset + 53, memoryBytes.size(), memoryBytes.data()));
    assert(std::memcmp(memoryBytes.data(), expected.data() + first->DataOffset + 53, memoryBytes.size()) == 0);

    std::atomic<unsigned> ready{0};
    std::atomic<bool> start{false};
    std::array<std::thread, 8> threads;
    for (auto& thread : threads)
    {
        thread = std::thread([&]() {
            ++ready;
            while (!start.load())
            {
                std::this_thread::yield();
            }
            for (size_t repeat = 0; repeat < 4; ++repeat)
            {
                for (size_t i = 0; i < entries.size(); ++i)
                {
                    const PackageIndexEntry* entry = index.GetEntry(i);
                    assert(entry != nullptr);
                    std::vector<uint8_t> actual(entries[i].Payload.size());
                    assert(source->ReadRange(entry->DataOffset, actual.size(), actual.data()));
                    assert(actual == entries[i].Payload);
                    if (i + 1 < entries.size())
                    {
                        const PackageIndexEntry* next = index.GetEntry(i + 1);
                        const uint64_t startOffset = entry->DataOffset + entry->StoredSize - 37;
                        const size_t crossSize = static_cast<size_t>(next->DataOffset + 61 - startOffset);
                        std::vector<uint8_t> cross(crossSize);
                        assert(source->ReadRange(startOffset, cross.size(), cross.data()));
                        assert(std::memcmp(cross.data(), expected.data() + startOffset, cross.size()) == 0);
                    }
                    const size_t partialSize = (std::min)(size_t{113}, actual.size() - 53);
                    std::array<uint8_t, 113> partial{};
                    assert(source->ReadRange(entry->DataOffset + 53, partialSize, partial.data()));
                    assert(std::memcmp(partial.data(), entries[i].Payload.data() + 53, partialSize) == 0);
                }
            }
        });
    }
    while (ready.load() != threads.size())
    {
        std::this_thread::yield();
    }
    start = true;
    for (auto& thread : threads)
    {
        thread.join();
    }
    std::array<uint8_t, 2> outOfRange{};
    assert(!source->ReadRange(source->GetSize() - 1, outOfRange.size(), outOfRange.data()));

    PackageIndexEntry textureEntry;
    assert(index.Find("texture.nvtex", textureType, textureEntry));
    const CookedTextureMip& mip = parsed.Texture.Mips[1];
    const uint64_t mipOffset = textureEntry.DataOffset + mip.DataOffset;
    std::vector<uint8_t> mipBytes(mip.DataSize);
    assert(source->ReadRange(mipOffset, mipBytes.size(), mipBytes.data()));
    std::vector<uint8_t> fullFile(expected.size());
    {
        std::ifstream input(path, std::ios::binary);
        assert(input.is_open());
        input.read(reinterpret_cast<char*>(fullFile.data()), static_cast<std::streamsize>(fullFile.size()));
        assert(input.gcount() == static_cast<std::streamsize>(fullFile.size()));
    }
    assert(std::memcmp(mipBytes.data(), fullFile.data() + mipOffset, mipBytes.size()) == 0);
    source.reset();
    std::filesystem::remove_all(root);
    std::cout << "PackageRangeReadTest passed\n";
    return 0;
}
