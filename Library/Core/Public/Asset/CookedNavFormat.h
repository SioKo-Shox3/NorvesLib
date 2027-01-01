#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

// ナビゲーション格子の焼き込み形式と、タイル単位で読み書きするための入口。
namespace NorvesLib::Core::Asset
{
    namespace CookedNavFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'N', 'A', 'V', 'v', '0', '\0'};
        inline constexpr size_t MagicSize = sizeof(Magic);
        inline constexpr uint16_t VersionMajor = 0;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t HeaderSize = 128;
        inline constexpr uint32_t TileRecordSize = 32;
        inline constexpr uint32_t PayloadAlignment = 64;
        inline constexpr uint32_t BytesPerCell = 10;
        inline constexpr uint32_t MaxTileCells = 1024;
        inline constexpr uint8_t KnownCellFlagsMask = 0x1F;
        // 通行を阻む旗の集合は AI の kNavBlockingFlags と同じ値。
        inline constexpr uint8_t BlockingCellFlagsMask = 0x1D;
        inline constexpr AssetPackageFourCC PackageEntryType = MakeAssetPackageFourCC('N', 'a', 'v', '0');
        inline constexpr const char* ManifestFormat = "nvnav.v0";

        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t HeaderSize = 8;
            inline constexpr size_t VersionMajor = 12;
            inline constexpr size_t VersionMinor = 14;
            inline constexpr size_t EndianMarker = 16;
            inline constexpr size_t Flags = 20;
            inline constexpr size_t FileSize = 24;
            inline constexpr size_t PayloadHash = 32;
            inline constexpr size_t SourceTerrainHash = 40;
            inline constexpr size_t OriginX = 48;
            inline constexpr size_t OriginZ = 56;
            inline constexpr size_t CellSize = 64;
            inline constexpr size_t TileCells = 68;
            inline constexpr size_t TileMinX = 72;
            inline constexpr size_t TileMinZ = 76;
            inline constexpr size_t TileCountX = 80;
            inline constexpr size_t TileCountZ = 84;
            inline constexpr size_t TileRecordCount = 88;
            inline constexpr size_t TileRecordSize = 92;
            inline constexpr size_t MaxWalkableSlopeDegrees = 96;
            inline constexpr size_t CliffStepHeight = 100;
            inline constexpr size_t ShallowWaterDepth = 104;
            inline constexpr size_t DeepWaterDepth = 108;
            inline constexpr size_t TileTableOffset = 112;
            inline constexpr size_t PayloadOffset = 120;
        }

        namespace TileRecordOffset
        {
            inline constexpr size_t TileX = 0;
            inline constexpr size_t TileZ = 4;
            inline constexpr size_t DataOffset = 8;
            inline constexpr size_t DataSize = 16;
            inline constexpr size_t RegionBase = 24;
            inline constexpr size_t RegionCount = 28;
            inline constexpr size_t Layer = 30;
        }

        static_assert(MagicSize == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::PayloadOffset + sizeof(uint64_t) == HeaderSize);
        static_assert(TileRecordOffset::Layer + sizeof(uint16_t) == TileRecordSize);
    }

    enum class CookedNavChannel : uint8_t
    {
        Height, Flags, SlopeQ, ClearanceQ, GrassQ, Region
    };

    [[nodiscard]] constexpr uint64_t GetCookedNavChannelOffset(CookedNavChannel channel, uint32_t cellCount) noexcept
    {
        switch (channel)
        {
        case CookedNavChannel::Height:     return 0;
        case CookedNavChannel::Flags:      return 4ull * cellCount;
        case CookedNavChannel::SlopeQ:     return 5ull * cellCount;
        case CookedNavChannel::ClearanceQ: return 6ull * cellCount;
        case CookedNavChannel::GrassQ:     return 7ull * cellCount;
        case CookedNavChannel::Region:     return 8ull * cellCount;
        }
        return 0;
    }

    [[nodiscard]] constexpr uint64_t GetCookedNavChannelSize(CookedNavChannel channel, uint32_t cellCount) noexcept
    {
        switch (channel)
        {
        case CookedNavChannel::Height: return 4ull * cellCount;
        case CookedNavChannel::Flags:
        case CookedNavChannel::SlopeQ:
        case CookedNavChannel::ClearanceQ:
        case CookedNavChannel::GrassQ: return cellCount;
        case CookedNavChannel::Region: return 2ull * cellCount;
        }
        return 0;
    }

    static_assert(GetCookedNavChannelOffset(CookedNavChannel::Region, 1) +
                  GetCookedNavChannelSize(CookedNavChannel::Region, 1) == CookedNavFormatV0::BytesPerCell);

    enum class CookedNavParseStatus : uint8_t
    {
        Success,
        InvalidBlob,
        HeaderTooSmall,
        BadMagic,
        UnsupportedVersion,
        EndianMismatch,
        HeaderSizeMismatch,
        FileSizeMismatch,
        ReservedFieldNonZero,
        PayloadHashMismatch,
        InvalidGrid,
        InvalidBakeSettings,
        RecordSizeMismatch,
        TableLayoutMismatch,
        IntegerOverflow,
        TileIndexOutOfRange,
        TileOrderMismatch,
        TileRangeMismatch,
        RegionBaseMismatch,
        InvalidCellData,
        RegionOutOfRange,
        RegionFlagsMismatch,
    };

    struct CookedNavBakeSettings
    {
        float MaxWalkableSlopeDegrees = 0;
        float CliffStepHeight = 0;
        float ShallowWaterDepth = 0;
        float DeepWaterDepth = 0;
    };

    struct CookedNavTile
    {
        int32_t TileX = 0;
        int32_t TileZ = 0;
        uint16_t Layer = 0;
        uint64_t DataOffset = 0;
        uint64_t DataSize = 0;
        uint32_t RegionBase = 0;
        uint16_t RegionCount = 0;
    };

    struct CookedNavData
    {
        AssetBlob SourceBlob;
        uint64_t PayloadHash = 0;
        uint64_t SourceTerrainHash = 0;
        double OriginX = 0;
        double OriginZ = 0;
        float CellSize = 0;
        uint32_t TileCells = 0;
        int32_t TileMinX = 0;
        int32_t TileMinZ = 0;
        uint32_t TileCountX = 0;
        uint32_t TileCountZ = 0;
        CookedNavBakeSettings Bake;
        Container::VariableArray<CookedNavTile> Tiles;
        // 層 0（地表）の座標から表の添字を引く。欠けたタイルは UINT32_MAX。
        Container::VariableArray<uint32_t> TileIndexByCoord;

        [[nodiscard]] uint32_t GetCellCount() const noexcept { return TileCells * TileCells; }
        // 見つかったときだけ、全層を通した表の添字を outIndex に返す。
        [[nodiscard]] const CookedNavTile* FindTile(int32_t tileX, int32_t tileZ, uint32_t* outIndex = nullptr,
                                                   uint16_t layer = 0) const noexcept;
        // ビューの寿命は SourceBlob のバイト列に従う。
        [[nodiscard]] Container::Span<const uint8_t> GetChannelBytes(uint32_t tileIndex, CookedNavChannel channel) const noexcept;
        [[nodiscard]] float ReadHeight(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
        [[nodiscard]] uint8_t ReadFlags(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
        [[nodiscard]] uint8_t ReadSlopeQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
        [[nodiscard]] uint8_t ReadClearanceQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
        [[nodiscard]] uint8_t ReadGrassQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
        [[nodiscard]] uint16_t ReadRegion(uint32_t tileIndex, uint32_t cellIndex) const noexcept;
    };

    struct CookedNavParseResult
    {
        CookedNavParseStatus Status = CookedNavParseStatus::InvalidBlob;
        CookedNavData Nav;
        [[nodiscard]] bool Succeeded() const noexcept { return Status == CookedNavParseStatus::Success; }
    };

    // 40 バイト以上ではハッシュ欄を飛ばし、その前後のバイト列に続けて FNV-1a64 を適用する。
    [[nodiscard]] constexpr uint64_t ComputeCookedNavFileHash(Container::Span<const uint8_t> bytes) noexcept
    {
        uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            if (bytes.size() >= 40 && i >= 32 && i < 40)
            {
                continue;
            }
            hash ^= bytes[i];
            hash *= AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    [[nodiscard]] CookedNavParseResult ParseCookedNav(AssetBlob sourceBlob);
    [[nodiscard]] const char* GetCookedNavParseStatusName(CookedNavParseStatus status) noexcept;

    struct CookedNavTileDesc
    {
        int32_t TileX = 0;
        int32_t TileZ = 0;
        uint16_t Layer = 0;
        uint16_t RegionCount = 0;
        Container::Span<const float> Height;
        Container::Span<const uint8_t> Flags, SlopeQ, ClearanceQ, GrassQ;
        Container::Span<const uint16_t> Region;
    };

    struct CookedNavWriteDesc
    {
        uint64_t SourceTerrainHash = 0;
        double OriginX = 0;
        double OriginZ = 0;
        float CellSize = 0;
        uint32_t TileCells = 0;
        CookedNavBakeSettings Bake;
        Container::VariableArray<CookedNavTileDesc> Tiles;
    };

    enum class CookedNavWriteStatus : uint8_t
    {
        Success, InvalidGrid, InvalidBakeSettings, NoTiles, DuplicateTile, ChannelSizeMismatch,
        InvalidCellData, RegionOutOfRange, IntegerOverflow, RegionFlagsMismatch
    };

    // (Layer, TileZ, TileX) の昇順に書き出す。失敗時は outBytes を空にする。
    [[nodiscard]] CookedNavWriteStatus WriteCookedNav(const CookedNavWriteDesc& desc, Container::VariableArray<uint8_t>& outBytes);
}
