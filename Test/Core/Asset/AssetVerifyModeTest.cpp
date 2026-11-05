#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetSystem.h"
#include "Asset/CookedTextureFormat.h"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <tchar.h>
#include <vector>
#if defined(_MSC_VER)
#include <crtdbg.h>
#endif

#undef assert
#define assert(expression)                                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expression))                                                                                             \
        {                                                                                                              \
            std::cerr << "Assertion failed: " << #expression << " at " << __FILE__ << ":" << __LINE__ << "\n";       \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

using namespace NorvesLib::Core::Asset;
using NorvesLib::Core::Container::AnsiString;
using NorvesLib::Core::Container::String;
using namespace NorvesLib::Core::Asset::AssetPackageFormatV1;
namespace TextureFormat = NorvesLib::Core::Asset::CookedTextureFormatV0;

namespace
{
    struct TestPackageEntry
    {
        std::string Name;
        AssetPackageFourCC Type = 0;
        std::vector<uint8_t> Payload;
    };

    std::filesystem::path CreateTestRoot()
    {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::filesystem::path root = std::filesystem::temp_directory_path() / ("NorvesLibAssetVerifyModeTest_" + std::to_string(now));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        return root;
    }

    std::string ToAssetString(const std::filesystem::path &path)
    {
        return path.generic_string();
    }

    std::string ToStdString(const AnsiString &text)
    {
        return std::string(text.data(), text.size());
    }

    String ToCoreString(const std::string &text)
    {
#if defined(UNICODE)
        std::wstring wide;
        wide.reserve(text.size());
        for (const char character : text)
        {
            wide.push_back(static_cast<wchar_t>(static_cast<unsigned char>(character)));
        }
        return String(wide.c_str());
#else
        return String(text.c_str());
#endif
    }

    size_t AlignUp(size_t value, size_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    void WriteLe16(std::vector<uint8_t> &bytes, size_t offset, uint16_t value)
    {
        bytes[offset + 0] = static_cast<uint8_t>(value & 0xffu);
        bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
    }

    void WriteLe32(std::vector<uint8_t> &bytes, size_t offset, uint32_t value)
    {
        bytes[offset + 0] = static_cast<uint8_t>(value & 0xffu);
        bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
        bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xffu);
        bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xffu);
    }

    void WriteLe64(std::vector<uint8_t> &bytes, size_t offset, uint64_t value)
    {
        WriteLe32(bytes, offset, static_cast<uint32_t>(value & 0xffffffffull));
        WriteLe32(bytes, offset + 4, static_cast<uint32_t>((value >> 32) & 0xffffffffull));
    }

    std::vector<uint8_t> BuildPackage(const std::vector<TestPackageEntry> &entries)
    {
        const size_t alignment = MinimumAlignment;
        const size_t entryTableOffset = HeaderSize;
        const size_t entryTableSize = entries.size() * EntryRecordSize;
        const size_t nameTableOffset = AlignUp(entryTableOffset + entryTableSize, alignment);

        size_t nameTableSize = 0;
        for (const TestPackageEntry &entry : entries)
        {
            nameTableSize += entry.Name.size();
        }

        const size_t blobDataOffset = AlignUp(nameTableOffset + nameTableSize, alignment);
        size_t packageSize = blobDataOffset;
        for (const TestPackageEntry &entry : entries)
        {
            packageSize = AlignUp(packageSize, alignment);
            packageSize += entry.Payload.size();
        }

        std::vector<uint8_t> bytes(packageSize, 0);
        std::memcpy(bytes.data() + HeaderOffset::Magic, Magic, MagicSize);
        WriteLe32(bytes, HeaderOffset::HeaderSize, static_cast<uint32_t>(HeaderSize));
        WriteLe16(bytes, HeaderOffset::VersionMajor, VersionMajor);
        WriteLe16(bytes, HeaderOffset::VersionMinor, VersionMinor);
        WriteLe32(bytes, HeaderOffset::EndianMarker, EndianMarker);
        WriteLe32(bytes, HeaderOffset::EntryRecordSize, static_cast<uint32_t>(EntryRecordSize));
        WriteLe64(bytes, HeaderOffset::PackageSize, static_cast<uint64_t>(packageSize));
        WriteLe32(bytes, HeaderOffset::EntryCount, static_cast<uint32_t>(entries.size()));
        WriteLe32(bytes, HeaderOffset::Flags, 0);
        WriteLe64(bytes, HeaderOffset::EntryTableOffset, static_cast<uint64_t>(entryTableOffset));
        WriteLe64(bytes, HeaderOffset::EntryTableSize, static_cast<uint64_t>(entryTableSize));
        WriteLe64(bytes, HeaderOffset::NameTableOffset, static_cast<uint64_t>(nameTableOffset));
        WriteLe64(bytes, HeaderOffset::NameTableSize, static_cast<uint64_t>(nameTableSize));
        WriteLe64(bytes, HeaderOffset::BlobDataOffset, static_cast<uint64_t>(blobDataOffset));
        WriteLe32(bytes, HeaderOffset::Alignment, static_cast<uint32_t>(alignment));
        WriteLe32(bytes, HeaderOffset::Reserved0, 0);
        WriteLe64(bytes, HeaderOffset::Reserved1, 0);

        size_t nameCursor = nameTableOffset;
        size_t dataCursor = blobDataOffset;
        for (size_t index = 0; index < entries.size(); ++index)
        {
            const TestPackageEntry &entry = entries[index];
            const size_t recordOffset = entryTableOffset + index * EntryRecordSize;
            const size_t nameOffset = nameCursor;
            for (const char character : entry.Name)
            {
                bytes[nameCursor++] = static_cast<uint8_t>(character);
            }

            dataCursor = AlignUp(dataCursor, alignment);
            const size_t dataOffset = dataCursor;
            for (const uint8_t value : entry.Payload)
            {
                bytes[dataCursor++] = value;
            }

            WriteLe64(bytes, recordOffset + EntryOffset::NameOffset, static_cast<uint64_t>(nameOffset));
            WriteLe32(bytes, recordOffset + EntryOffset::NameSize, static_cast<uint32_t>(entry.Name.size()));
            WriteLe32(bytes, recordOffset + EntryOffset::Type, entry.Type);
            WriteLe32(bytes, recordOffset + EntryOffset::Compression, static_cast<uint32_t>(AssetPackageCompression::None));
            WriteLe32(bytes, recordOffset + EntryOffset::Flags, 0);
            WriteLe64(bytes, recordOffset + EntryOffset::DataOffset, static_cast<uint64_t>(dataOffset));
            WriteLe64(bytes, recordOffset + EntryOffset::StoredSize, static_cast<uint64_t>(entry.Payload.size()));
            WriteLe64(bytes, recordOffset + EntryOffset::UncompressedSize, static_cast<uint64_t>(entry.Payload.size()));
            WriteLe64(bytes, recordOffset + EntryOffset::PayloadHash, ComputeAssetPackagePayloadHash(entry.Payload.data(), entry.Payload.size()));
            WriteLe64(bytes, recordOffset + EntryOffset::Reserved0, 0);
        }

        return bytes;
    }

    void WriteBinaryFile(const std::filesystem::path &path, const std::vector<uint8_t> &bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output.is_open());
        if (!bytes.empty())
        {
            output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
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

}

int main()
{
#if defined(_MSC_VER)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    std::cout << "AssetVerifyModeTest start\n";
    const std::filesystem::path root = CreateTestRoot();
    const auto texture = BuildTexture();
    const auto package = BuildPackage({
        {"texture.nvtex", MakeAssetPackageFourCC('T', 'e', 'x', '0'), texture},
        {"other.bin", RawEntryType, std::vector<uint8_t>(1024, 0x5a)}});
    const auto packagePath = root / "Cooked" / "Verify.nvpkg";
    WriteBinaryFile(packagePath, package);

    const std::string json =
        "{\"version\":1,\"assets\":[{"
        "\"logical_path\":\"Textures/Verify.png\",\"kind\":\"texture\","
        "\"source_hash\":\"0000000000000001\",\"variant\":\"default\","
        "\"format\":\"nvtex.v0.rgba8.linear\",\"cooked_package\":\"Cooked/Verify.nvpkg\","
        "\"entry_name\":\"texture.nvtex\",\"entry_type\":\"Tex0\",\"cooked_hash\":\"" +
        ToStdString(FormatAssetHashHex(ComputeAssetPackagePayloadHash(texture.data(), texture.size()))) +
        "\",\"cooked_version\":0}]}";
    WriteBinaryFile(root / "manifest.json", std::vector<uint8_t>(json.begin(), json.end()));
    const String manifest = ToCoreString(json);
    const AnsiString assetRoot(ToAssetString(root).c_str());
    size_t textureOffset = 0;

    {
        // None は解決から NVTEX の解析まで、バイト列をハッシュしない。
        AssetSystem system(assetRoot);
        system.SetVerifyMode(AssetVerifyMode::None);
        assert(system.LoadManifestFromJsonText(manifest));
        ResetAssetVerifyHashedBytesOnThisThread();
        const auto resolved = system.ResolveAsset("Textures/Verify.png", AssetKind::Texture);
        assert(resolved.UsedCooked());
        assert(GetAssetVerifyHashedBytesOnThisThread() == 0);
        assert(ParseCookedTexture(resolved.Blob, true, AssetVerifyMode::None).Succeeded());
        assert(GetAssetVerifyHashedBytesOnThisThread() == 0);
        textureOffset = resolved.Entry.DataOffset;
    }

    {
        // 索引とマニフェストのハッシュを保ったまま、対象の内容だけを壊す。
        auto corrupted = package;
        corrupted[textureOffset + texture.size() - 1] ^= 1;
        WriteBinaryFile(packagePath, corrupted);
        AssetSystem fullSystem(assetRoot);
        fullSystem.SetVerifyMode(AssetVerifyMode::Full);
        assert(fullSystem.LoadManifestFromJsonText(manifest));
        const auto resolved = fullSystem.ResolveAsset("Textures/Verify.png", AssetKind::Texture);
        assert(!resolved.Succeeded());
        assert(resolved.Status == AssetResolveStatus::CookedPackageParseFailed);

        AssetSystem noneSystem(assetRoot);
        noneSystem.SetVerifyMode(AssetVerifyMode::None);
        assert(noneSystem.LoadManifestFromJsonText(manifest));
        assert(noneSystem.ResolveAsset("Textures/Verify.png", AssetKind::Texture).UsedCooked());
    }
    WriteBinaryFile(packagePath, package);

    for (const auto mode : {AssetVerifyMode::Full, AssetVerifyMode::IndexOnly})
    {
        AssetSystem system(assetRoot);
        system.SetVerifyMode(mode);
        assert(system.LoadManifestFromJsonText(manifest));
        ResetAssetVerifyHashedBytesOnThisThread();
        const auto before = GetAssetVerifyHashedBytesOnThisThread();
        const auto resolved = system.ResolveAsset("Textures/Verify.png", AssetKind::Texture);
        assert(resolved.UsedCooked());
        const auto parsed = ParseCookedTexture(resolved.Blob, true,
            (mode == AssetVerifyMode::Full && !resolved.bPayloadHashVerified)
                ? AssetVerifyMode::Full : AssetVerifyMode::None);
        assert(parsed.Succeeded());
        const auto hashedBytes = GetAssetVerifyHashedBytesOnThisThread() - before;
        assert(hashedBytes <= resolved.Entry.StoredSize);
        if (mode == AssetVerifyMode::Full)
        {
            assert(hashedBytes == resolved.Entry.StoredSize);
        }
        else
        {
            // 同じ索引のエントリは、二度目には検証済みとして再利用する。
            const auto beforeSecond = GetAssetVerifyHashedBytesOnThisThread();
            const auto second = system.ResolveAsset("Textures/Verify.png", AssetKind::Texture);
            assert(second.UsedCooked());
            assert(GetAssetVerifyHashedBytesOnThisThread() - beforeSecond == 0);
        }
    }

    std::filesystem::remove_all(root);
    std::cout << "AssetVerifyModeTest passed\n";
    return 0;
}
