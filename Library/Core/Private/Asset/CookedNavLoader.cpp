// NVNAV v0 のヘッダ・タイル表・セルを検査し、同じ配置規則で書き出す。
#include "Asset/CookedNavFormat.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedNavFormatV0;
        namespace H = CookedNavFormatV0::HeaderOffset;
        namespace R = CookedNavFormatV0::TileRecordOffset;
        using Channel = CookedNavChannel;
        using ParseStatus = CookedNavParseStatus;
        using WriteStatus = CookedNavWriteStatus;

        struct NavFormat
        {
            uint16_t Minor;
            uint32_t HeaderBytes;
            uint32_t CellBytes;
            uint8_t AllowedFlags;

            bool HasDirectionalSlope() const noexcept { return Minor == VersionMinorV01; }

            bool HasInvalidFlags(Container::Span<const uint8_t> flags) const noexcept
            {
                for (uint8_t value : flags)
                {
                    if ((value & ~AllowedFlags) != 0 ||
                        ((value & DirectionalSlopeFlag) != 0 && (value & SteepSlopeFlag) == 0))
                    {
                        return true;
                    }
                }
                return false;
            }
        };

        constexpr NavFormat FormatV00{VersionMinor, HeaderSize, BytesPerCell, KnownCellFlagsMask};
        constexpr NavFormat FormatV01{VersionMinorV01, HeaderSizeV01, BytesPerCellV01, KnownCellFlagsMaskV01};

        // コピー先の整列に依存せず、浮動小数点数も元のビット列のまま運ぶ。
        template<class T>
        T ReadLe(const uint8_t* bytes) noexcept
        {
            T value;
            std::memcpy(&value, bytes, sizeof(T));
            if constexpr (std::endian::native == std::endian::big)
            {
                auto* first = reinterpret_cast<unsigned char*>(&value);
                std::reverse(first, first + sizeof(T));
            }
            return value;
        }

        template<class T>
        void WriteLe(uint8_t* bytes, T value) noexcept
        {
            std::memcpy(bytes, &value, sizeof(T));
            if constexpr (std::endian::native == std::endian::big)
            {
                std::reverse(bytes, bytes + sizeof(T));
            }
        }

        bool IsValidGrid(double originX, double originZ, float cellSize, uint32_t tileCells) noexcept
        {
            return std::isfinite(originX) && std::isfinite(originZ) && std::isfinite(cellSize) && cellSize > 0 &&
                   tileCells >= 1 && tileCells <= MaxTileCells;
        }

        bool IsValidBake(const CookedNavBakeSettings& bake) noexcept
        {
            constexpr float verticalDegrees = 90.0f;
            const auto valid = [](float value) { return std::isfinite(value) && value >= 0; };
            return valid(bake.MaxWalkableSlopeDegrees) && valid(bake.CliffStepHeight) &&
                   valid(bake.ShallowWaterDepth) && valid(bake.DeepWaterDepth) &&
                   valid(bake.AbsoluteMaxSlopeDegrees) && bake.AbsoluteMaxSlopeDegrees <= verticalDegrees;
        }

        uint64_t AlignPayload(uint64_t offset) noexcept
        {
            return (offset + PayloadAlignment - 1) & ~uint64_t(PayloadAlignment - 1);
        }

        // 件数は u32、タイルの一辺は最大 1024 なので、最後の本体の終端も u64 に収まる。
        struct TileLayout
        {
            uint64_t TableEnd;
            uint64_t PayloadOffset;
            uint64_t DataSize;
            uint64_t Stride;

            TileLayout(const NavFormat& format, uint32_t records, uint32_t cells)
                : TableEnd(format.HeaderBytes + uint64_t(records) * TileRecordSize),
                  PayloadOffset(AlignPayload(TableEnd)), DataSize(uint64_t(cells) * format.CellBytes),
                  Stride(AlignPayload(DataSize)) {}

            uint64_t TileOffset(uint32_t i) const noexcept { return PayloadOffset + i * Stride; }
        };

        template<class T>
        bool TilePrecedes(const T& a, const T& b) noexcept
        {
            if (a.Layer != b.Layer)
            {
                return a.Layer < b.Layer;
            }
            return a.TileZ < b.TileZ || (a.TileZ == b.TileZ && a.TileX < b.TileX);
        }

        bool IsValidRecordCount(Container::Span<const uint8_t> bytes, const NavFormat& format,
                                uint64_t gridSize, uint32_t records) noexcept
        {
            // 格子の広さに層数を掛けると u64 を超え得るので、件数を層数で割って切り上げる。
            constexpr uint64_t layerCount = uint64_t(UINT16_MAX) + 1;
            if (gridSize == 0 || records == 0 || (records + layerCount - 1) / layerCount > gridSize)
            {
                return false;
            }
            if (records <= gridSize)
            {
                return true;
            }

            // 地表だけの件数超過は InvalidGrid とする。正しい並びなら末尾で別の層が見つかる。
            const uint64_t tableEnd = format.HeaderBytes + uint64_t(records) * TileRecordSize;
            if (tableEnd > bytes.size())
            {
                return false;
            }
            for (uint64_t end = tableEnd; end > format.HeaderBytes; end -= TileRecordSize)
            {
                if (ReadLe<uint16_t>(bytes.data() + end - TileRecordSize + R::Layer) != 0)
                {
                    return true;
                }
            }
            return false;
        }

        bool GetCoordinateIndex(const CookedNavData& nav, int32_t x, int32_t z, uint64_t& index) noexcept
        {
            const int64_t dx = int64_t(x) - nav.TileMinX;
            const int64_t dz = int64_t(z) - nav.TileMinZ;
            if (dx < 0 || dz < 0 || dx >= nav.TileCountX || dz >= nav.TileCountZ)
            {
                return false;
            }
            index = uint64_t(dz) * nav.TileCountX + uint64_t(dx);
            return true;
        }

        bool RegionMatchesFlags(uint8_t flags, uint16_t region) noexcept
        {
            const bool blocked = (flags & BlockingCellFlagsMask) != 0;
            return blocked == (region == 0);
        }

        template<class T>
        T ReadCell(Container::Span<const uint8_t> channel, uint32_t cellIndex, T fallback) noexcept
        {
            if (cellIndex >= channel.size() / sizeof(T))
            {
                return fallback;
            }
            return ReadLe<T>(channel.data() + size_t(cellIndex) * sizeof(T));
        }
    }

    const CookedNavTile* CookedNavData::FindTile(int32_t tileX, int32_t tileZ, uint32_t* outIndex, uint16_t layer) const noexcept
    {
        uint32_t index;
        if (layer == 0)
        {
            uint64_t coord;
            if (!GetCoordinateIndex(*this, tileX, tileZ, coord) || coord >= TileIndexByCoord.size())
            {
                return nullptr;
            }
            index = TileIndexByCoord[static_cast<size_t>(coord)];
            if (index == UINT32_MAX || index >= Tiles.size())
            {
                return nullptr;
            }
        }
        else
        {
            const CookedNavTile key{.TileX = tileX, .TileZ = tileZ, .Layer = layer};
            const auto it = std::lower_bound(Tiles.begin(), Tiles.end(), key, TilePrecedes<CookedNavTile>);
            if (it == Tiles.end() || TilePrecedes(key, *it))
            {
                return nullptr;
            }
            index = static_cast<uint32_t>(it - Tiles.begin());
        }
        if (outIndex)
        {
            *outIndex = index;
        }
        return &Tiles[index];
    }

    Container::Span<const uint8_t> CookedNavData::GetChannelBytes(uint32_t tileIndex, Channel channel) const noexcept
    {
        if (tileIndex >= Tiles.size() || TileCells > MaxTileCells ||
            (channel == Channel::DirectionalClearanceQ && !bHasDirectionalSlope))
        {
            return {};
        }
        const CookedNavTile& tile = Tiles[tileIndex];
        const uint64_t offset = GetCookedNavChannelOffset(channel, GetCellCount());
        const uint64_t size = GetCookedNavChannelSize(channel, GetCellCount());
        if (size == 0 || offset + size > tile.DataSize || tile.DataOffset > SourceBlob.GetSize() ||
            tile.DataSize > SourceBlob.GetSize() - tile.DataOffset)
        {
            return {};
        }
        return {SourceBlob.GetData() + tile.DataOffset + offset, static_cast<size_t>(size)};
    }

    float CookedNavData::ReadHeight(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::Height), cellIndex, std::numeric_limits<float>::quiet_NaN());
    }

    uint8_t CookedNavData::ReadFlags(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::Flags), cellIndex, uint8_t{0});
    }

    uint8_t CookedNavData::ReadSlopeQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::SlopeQ), cellIndex, uint8_t{0});
    }

    uint8_t CookedNavData::ReadClearanceQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::ClearanceQ), cellIndex, uint8_t{0});
    }

    uint8_t CookedNavData::ReadDirectionalClearanceQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        if (!bHasDirectionalSlope)
        {
            return ReadClearanceQ(tileIndex, cellIndex);
        }
        return ReadCell(GetChannelBytes(tileIndex, Channel::DirectionalClearanceQ), cellIndex, uint8_t{0});
    }

    uint8_t CookedNavData::ReadGrassQ(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::GrassQ), cellIndex, uint8_t{0});
    }

    uint16_t CookedNavData::ReadRegion(uint32_t tileIndex, uint32_t cellIndex) const noexcept
    {
        return ReadCell(GetChannelBytes(tileIndex, Channel::Region), cellIndex, uint16_t{0});
    }

    CookedNavParseResult ParseCookedNav(AssetBlob sourceBlob)
    {
        const auto bytes = sourceBlob.GetSpan();
        if (!sourceBlob.IsValid() || bytes.empty())
        {
            return {ParseStatus::InvalidBlob};
        }
        if (bytes.size() < HeaderSize)
        {
            return {ParseStatus::HeaderTooSmall};
        }
        const uint8_t* data = bytes.data();
        if (std::memcmp(data + H::Magic, Magic, MagicSize) != 0)
        {
            return {ParseStatus::BadMagic};
        }
        const uint16_t minor = ReadLe<uint16_t>(data + H::VersionMinor);
        if (ReadLe<uint16_t>(data + H::VersionMajor) != VersionMajor || (minor != FormatV00.Minor && minor != FormatV01.Minor))
        {
            return {ParseStatus::UnsupportedVersion};
        }
        const auto& format = minor == FormatV01.Minor ? FormatV01 : FormatV00;
        if (bytes.size() < format.HeaderBytes)
        {
            return {ParseStatus::HeaderTooSmall};
        }
        if (ReadLe<uint32_t>(data + H::EndianMarker) != EndianMarker)
        {
            return {ParseStatus::EndianMismatch};
        }
        if (ReadLe<uint32_t>(data + H::HeaderSize) != format.HeaderBytes)
        {
            return {ParseStatus::HeaderSizeMismatch};
        }
        if (ReadLe<uint64_t>(data + H::FileSize) != bytes.size())
        {
            return {ParseStatus::FileSizeMismatch};
        }
        if (ReadLe<uint32_t>(data + H::Flags) != 0 ||
            (format.HasDirectionalSlope() &&
             std::any_of(data + H::Reserved, data + format.HeaderBytes, [](uint8_t b) { return b != 0; })))
        {
            return {ParseStatus::ReservedFieldNonZero};
        }

        CookedNavData nav;
        nav.bHasDirectionalSlope = format.HasDirectionalSlope();
        nav.PayloadHash = ReadLe<uint64_t>(data + H::PayloadHash);
        if (!sourceBlob.IsPackageVerified() && ComputeCookedNavFileHash(bytes) != nav.PayloadHash)
        {
            return {ParseStatus::PayloadHashMismatch};
        }
        nav.SourceTerrainHash = ReadLe<uint64_t>(data + H::SourceTerrainHash);
        nav.OriginX = ReadLe<double>(data + H::OriginX);
        nav.OriginZ = ReadLe<double>(data + H::OriginZ);
        nav.CellSize = ReadLe<float>(data + H::CellSize);
        nav.TileCells = ReadLe<uint32_t>(data + H::TileCells);
        nav.TileMinX = ReadLe<int32_t>(data + H::TileMinX);
        nav.TileMinZ = ReadLe<int32_t>(data + H::TileMinZ);
        nav.TileCountX = ReadLe<uint32_t>(data + H::TileCountX);
        nav.TileCountZ = ReadLe<uint32_t>(data + H::TileCountZ);
        const uint32_t records = ReadLe<uint32_t>(data + H::TileRecordCount);
        const uint64_t gridSize = uint64_t(nav.TileCountX) * nav.TileCountZ;
        if (!IsValidGrid(nav.OriginX, nav.OriginZ, nav.CellSize, nav.TileCells) ||
            !IsValidRecordCount(bytes, format, gridSize, records))
        {
            return {ParseStatus::InvalidGrid};
        }
        nav.Bake.MaxWalkableSlopeDegrees = ReadLe<float>(data + H::MaxWalkableSlopeDegrees);
        nav.Bake.CliffStepHeight = ReadLe<float>(data + H::CliffStepHeight);
        nav.Bake.ShallowWaterDepth = ReadLe<float>(data + H::ShallowWaterDepth);
        nav.Bake.DeepWaterDepth = ReadLe<float>(data + H::DeepWaterDepth);
        if (nav.bHasDirectionalSlope)
        {
            nav.Bake.AbsoluteMaxSlopeDegrees = ReadLe<float>(data + H::AbsoluteMaxSlopeDegrees);
        }
        if (!IsValidBake(nav.Bake) ||
            (nav.bHasDirectionalSlope && nav.Bake.AbsoluteMaxSlopeDegrees <= nav.Bake.MaxWalkableSlopeDegrees))
        {
            return {ParseStatus::InvalidBakeSettings};
        }
        if (ReadLe<uint32_t>(data + H::TileRecordSize) != TileRecordSize)
        {
            return {ParseStatus::RecordSizeMismatch};
        }
        const uint32_t cells = nav.GetCellCount();
        const TileLayout layout(format, records, cells);
        if (ReadLe<uint64_t>(data + H::TileTableOffset) != format.HeaderBytes ||
            ReadLe<uint64_t>(data + H::PayloadOffset) != layout.PayloadOffset || layout.PayloadOffset > bytes.size())
        {
            return {ParseStatus::TableLayoutMismatch};
        }
        if (gridSize > nav.TileIndexByCoord.max_size() || records > nav.Tiles.max_size())
        {
            return {ParseStatus::IntegerOverflow};
        }

        uint64_t previousEnd = layout.TableEnd;
        uint64_t regionBase = 0;
        for (uint32_t i = 0; i < records; ++i)
        {
            const uint8_t* record = data + format.HeaderBytes + uint64_t(i) * TileRecordSize;
            const uint64_t offset = layout.TileOffset(i);
            // 詰め物の長さは表の申告値に依存しない。途中で切れた本体は下の範囲検査で返す。
            const auto paddingEnd = std::min<uint64_t>(offset, bytes.size());
            if (std::any_of(data + previousEnd, data + paddingEnd, [](uint8_t b) { return b != 0; }))
            {
                return {ParseStatus::ReservedFieldNonZero};
            }
            CookedNavTile tile;
            tile.TileX = ReadLe<int32_t>(record + R::TileX);
            tile.TileZ = ReadLe<int32_t>(record + R::TileZ);
            tile.Layer = ReadLe<uint16_t>(record + R::Layer);
            tile.DataOffset = ReadLe<uint64_t>(record + R::DataOffset);
            tile.DataSize = ReadLe<uint64_t>(record + R::DataSize);
            tile.RegionBase = ReadLe<uint32_t>(record + R::RegionBase);
            tile.RegionCount = ReadLe<uint16_t>(record + R::RegionCount);
            uint64_t coord;
            if (!GetCoordinateIndex(nav, tile.TileX, tile.TileZ, coord))
            {
                return {ParseStatus::TileIndexOutOfRange};
            }
            if (i > 0 && !TilePrecedes(nav.Tiles.back(), tile))
            {
                return {ParseStatus::TileOrderMismatch};
            }
            const uint64_t end = offset + layout.DataSize;
            if (tile.DataOffset != offset || tile.DataSize != layout.DataSize || end > bytes.size() ||
                (i == records - 1 && end != bytes.size()))
            {
                return {ParseStatus::TileRangeMismatch};
            }
            if (tile.RegionBase != regionBase)
            {
                return {ParseStatus::RegionBaseMismatch};
            }
            regionBase += tile.RegionCount;
            if (regionBase > UINT32_MAX)
            {
                return {ParseStatus::IntegerOverflow};
            }
            const uint8_t* body = data + offset;
            const uint8_t* flags = body + GetCookedNavChannelOffset(Channel::Flags, cells);
            if (format.HasInvalidFlags({flags, cells}))
            {
                return {ParseStatus::InvalidCellData};
            }
            const uint8_t* regions = body + GetCookedNavChannelOffset(Channel::Region, cells);
            for (uint32_t cell = 0; cell < cells; ++cell)
            {
                const uint16_t region = ReadLe<uint16_t>(regions + cell * 2);
                if (region > tile.RegionCount)
                {
                    return {ParseStatus::RegionOutOfRange};
                }
                if (!RegionMatchesFlags(flags[cell], region))
                {
                    return {ParseStatus::RegionFlagsMismatch};
                }
            }
            nav.Tiles.push_back(tile);
            previousEnd = end;
        }

        // 疎な格子の座標表は本体をすべて検査してから確保する。
        try
        {
            nav.TileIndexByCoord.resize(static_cast<size_t>(gridSize), UINT32_MAX);
        }
        catch (const std::bad_alloc&)
        {
            return {ParseStatus::IntegerOverflow};
        }
        for (uint32_t i = 0; i < records; ++i)
        {
            const auto& tile = nav.Tiles[i];
            if (tile.Layer != 0)
            {
                break;
            }
            uint64_t coord = 0;
            GetCoordinateIndex(nav, tile.TileX, tile.TileZ, coord);
            nav.TileIndexByCoord[static_cast<size_t>(coord)] = i;
        }
        nav.SourceBlob = std::move(sourceBlob);
        return {ParseStatus::Success, std::move(nav)};
    }

    const char* GetCookedNavParseStatusName(CookedNavParseStatus status) noexcept
    {
        switch (status)
        {
        case ParseStatus::Success: return "Success";
        case ParseStatus::InvalidBlob: return "InvalidBlob";
        case ParseStatus::HeaderTooSmall: return "HeaderTooSmall";
        case ParseStatus::BadMagic: return "BadMagic";
        case ParseStatus::UnsupportedVersion: return "UnsupportedVersion";
        case ParseStatus::EndianMismatch: return "EndianMismatch";
        case ParseStatus::HeaderSizeMismatch: return "HeaderSizeMismatch";
        case ParseStatus::FileSizeMismatch: return "FileSizeMismatch";
        case ParseStatus::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case ParseStatus::PayloadHashMismatch: return "PayloadHashMismatch";
        case ParseStatus::InvalidGrid: return "InvalidGrid";
        case ParseStatus::InvalidBakeSettings: return "InvalidBakeSettings";
        case ParseStatus::RecordSizeMismatch: return "RecordSizeMismatch";
        case ParseStatus::TableLayoutMismatch: return "TableLayoutMismatch";
        case ParseStatus::IntegerOverflow: return "IntegerOverflow";
        case ParseStatus::TileIndexOutOfRange: return "TileIndexOutOfRange";
        case ParseStatus::TileOrderMismatch: return "TileOrderMismatch";
        case ParseStatus::TileRangeMismatch: return "TileRangeMismatch";
        case ParseStatus::RegionBaseMismatch: return "RegionBaseMismatch";
        case ParseStatus::InvalidCellData: return "InvalidCellData";
        case ParseStatus::RegionOutOfRange: return "RegionOutOfRange";
        case ParseStatus::RegionFlagsMismatch: return "RegionFlagsMismatch";
        }
        return "Unknown";
    }

    CookedNavWriteStatus WriteCookedNav(const CookedNavWriteDesc& desc, Container::VariableArray<uint8_t>& outBytes)
    {
        const auto fail = [&](WriteStatus status) {
            outBytes.clear();
            return status;
        };
        if (!IsValidGrid(desc.OriginX, desc.OriginZ, desc.CellSize, desc.TileCells))
        {
            return fail(WriteStatus::InvalidGrid);
        }
        if (!IsValidBake(desc.Bake))
        {
            return fail(WriteStatus::InvalidBakeSettings);
        }
        if (desc.Tiles.empty())
        {
            return fail(WriteStatus::NoTiles);
        }
        if (desc.Tiles.size() > UINT32_MAX)
        {
            return fail(WriteStatus::IntegerOverflow);
        }

        const auto& format = desc.Bake.AbsoluteMaxSlopeDegrees > desc.Bake.MaxWalkableSlopeDegrees ? FormatV01 : FormatV00;
        const uint32_t records = static_cast<uint32_t>(desc.Tiles.size());
        const uint32_t cells = desc.TileCells * desc.TileCells;
        const TileLayout layout(format, records, cells);
        const uint64_t fileSize = layout.TileOffset(records - 1) + layout.DataSize;
        Container::VariableArray<uint8_t> bytes;
        if (fileSize > bytes.max_size())
        {
            return fail(WriteStatus::IntegerOverflow);
        }
        Container::VariableArray<const CookedNavTileDesc*> ordered;
        ordered.reserve(records);
        int32_t minX = desc.Tiles.front().TileX;
        int32_t maxX = minX;
        int32_t minZ = desc.Tiles.front().TileZ;
        int32_t maxZ = minZ;
        for (const auto& tile : desc.Tiles)
        {
            ordered.push_back(&tile);
            minX = std::min(minX, tile.TileX);
            maxX = std::max(maxX, tile.TileX);
            minZ = std::min(minZ, tile.TileZ);
            maxZ = std::max(maxZ, tile.TileZ);
        }
        std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) {
            return TilePrecedes(*a, *b);
        });
        const uint64_t width = int64_t(maxX) - minX + 1;
        const uint64_t depth = int64_t(maxZ) - minZ + 1;
        if (width > UINT32_MAX || depth > UINT32_MAX || width * depth > Container::VariableArray<uint32_t>().max_size())
        {
            return fail(WriteStatus::IntegerOverflow);
        }

        const auto hasCells = [cells](const auto& span) { return span.size() == cells && span.data() != nullptr; };
        uint64_t regionTotal = 0;
        for (uint32_t i = 0; i < records; ++i)
        {
            const auto& tile = *ordered[i];
            if (i > 0 && !TilePrecedes(*ordered[i - 1], tile))
            {
                return fail(WriteStatus::DuplicateTile);
            }
            if (!format.HasDirectionalSlope() && !tile.DirectionalClearanceQ.empty())
            {
                return fail(WriteStatus::InvalidCellData);
            }
            if (!hasCells(tile.Height) || !hasCells(tile.Flags) || !hasCells(tile.SlopeQ) ||
                !hasCells(tile.ClearanceQ) || !hasCells(tile.GrassQ) || !hasCells(tile.Region) ||
                (!tile.DirectionalClearanceQ.empty() && !hasCells(tile.DirectionalClearanceQ)))
            {
                return fail(WriteStatus::ChannelSizeMismatch);
            }
            if (format.HasInvalidFlags(tile.Flags))
            {
                return fail(WriteStatus::InvalidCellData);
            }
            for (uint32_t cell = 0; cell < cells; ++cell)
            {
                const uint16_t region = tile.Region[cell];
                if (region > tile.RegionCount)
                {
                    return fail(WriteStatus::RegionOutOfRange);
                }
                if (!RegionMatchesFlags(tile.Flags[cell], region))
                {
                    return fail(WriteStatus::RegionFlagsMismatch);
                }
            }
            regionTotal += tile.RegionCount;
            if (regionTotal > UINT32_MAX)
            {
                return fail(WriteStatus::IntegerOverflow);
            }
        }

        // 予約欄と詰め物をゼロにし、入力が outBytes を参照していても最後まで保持する。
        bytes.resize(static_cast<size_t>(fileSize), 0);
        auto* data = bytes.data();
        std::memcpy(data + H::Magic, Magic, MagicSize);
        WriteLe(data + H::HeaderSize, format.HeaderBytes);
        WriteLe(data + H::VersionMajor, VersionMajor);
        WriteLe(data + H::VersionMinor, format.Minor);
        WriteLe(data + H::EndianMarker, EndianMarker);
        WriteLe(data + H::FileSize, fileSize);
        WriteLe(data + H::SourceTerrainHash, desc.SourceTerrainHash);
        WriteLe(data + H::OriginX, desc.OriginX);
        WriteLe(data + H::OriginZ, desc.OriginZ);
        WriteLe(data + H::CellSize, desc.CellSize);
        WriteLe(data + H::TileCells, desc.TileCells);
        WriteLe(data + H::TileMinX, minX);
        WriteLe(data + H::TileMinZ, minZ);
        WriteLe(data + H::TileCountX, static_cast<uint32_t>(width));
        WriteLe(data + H::TileCountZ, static_cast<uint32_t>(depth));
        WriteLe(data + H::TileRecordCount, records);
        WriteLe(data + H::TileRecordSize, TileRecordSize);
        WriteLe(data + H::MaxWalkableSlopeDegrees, desc.Bake.MaxWalkableSlopeDegrees);
        WriteLe(data + H::CliffStepHeight, desc.Bake.CliffStepHeight);
        WriteLe(data + H::ShallowWaterDepth, desc.Bake.ShallowWaterDepth);
        WriteLe(data + H::DeepWaterDepth, desc.Bake.DeepWaterDepth);
        WriteLe(data + H::TileTableOffset, uint64_t(format.HeaderBytes));
        WriteLe(data + H::PayloadOffset, layout.PayloadOffset);
        if (format.HasDirectionalSlope())
        {
            WriteLe(data + H::AbsoluteMaxSlopeDegrees, desc.Bake.AbsoluteMaxSlopeDegrees);
        }

        uint32_t regionBase = 0;
        for (uint32_t i = 0; i < records; ++i)
        {
            const auto& tile = *ordered[i];
            auto* record = data + format.HeaderBytes + uint64_t(i) * TileRecordSize;
            const uint64_t offset = layout.TileOffset(i);
            WriteLe(record + R::TileX, tile.TileX);
            WriteLe(record + R::TileZ, tile.TileZ);
            WriteLe(record + R::DataOffset, offset);
            WriteLe(record + R::DataSize, layout.DataSize);
            WriteLe(record + R::RegionBase, regionBase);
            WriteLe(record + R::RegionCount, tile.RegionCount);
            WriteLe(record + R::Layer, tile.Layer);
            regionBase += tile.RegionCount;

            auto* body = data + offset;
            std::memcpy(body + GetCookedNavChannelOffset(Channel::Flags, cells), tile.Flags.data(), cells);
            std::memcpy(body + GetCookedNavChannelOffset(Channel::SlopeQ, cells), tile.SlopeQ.data(), cells);
            std::memcpy(body + GetCookedNavChannelOffset(Channel::ClearanceQ, cells), tile.ClearanceQ.data(), cells);
            std::memcpy(body + GetCookedNavChannelOffset(Channel::GrassQ, cells), tile.GrassQ.data(), cells);
            if (format.HasDirectionalSlope())
            {
                const auto clearance = tile.DirectionalClearanceQ.empty() ? tile.ClearanceQ : tile.DirectionalClearanceQ;
                std::memcpy(body + GetCookedNavChannelOffset(Channel::DirectionalClearanceQ, cells), clearance.data(), cells);
            }
            auto* heights = body + GetCookedNavChannelOffset(Channel::Height, cells);
            auto* regions = body + GetCookedNavChannelOffset(Channel::Region, cells);
            for (uint32_t cell = 0; cell < cells; ++cell)
            {
                WriteLe(heights + cell * 4, tile.Height[cell]);
                WriteLe(regions + cell * 2, tile.Region[cell]);
            }
        }
        WriteLe(data + H::PayloadHash, ComputeCookedNavFileHash(bytes));
        outBytes.swap(bytes);
        return WriteStatus::Success;
    }
}
