// NVNAV のチャンネルと焼いたタイルの属性配列を対応づける。
#include "AI/Navigation/NavCookedTiles.h"

#include "AI/Navigation/NavRegionLabeling.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        template<class T>
        bool CopyChannel(const Core::Asset::CookedNavData& nav, uint32_t tileIndex, Core::Asset::CookedNavChannel channel,
                         Core::Container::VariableArray<T>& values)
        {
            const auto bytes = nav.GetChannelBytes(tileIndex, channel);
            if (bytes.size() != values.size() * sizeof(T))
            {
                return false;
            }
            std::memcpy(values.data(), bytes.data(), bytes.size());
            if constexpr (sizeof(T) > 1 && std::endian::native == std::endian::big)
            {
                for (T& value : values)
                {
                    auto* first = reinterpret_cast<unsigned char*>(&value);
                    std::reverse(first, first + sizeof(T));
                }
            }
            return true;
        }
    }

    NavBakeSettings ToNavBakeSettings(const Core::Asset::CookedNavBakeSettings& settings)
    {
        return {
            .MaxWalkableSlopeDegrees = settings.MaxWalkableSlopeDegrees,
            .CliffStepHeight = settings.CliffStepHeight,
            .ShallowWaterDepth = settings.ShallowWaterDepth,
            .DeepWaterDepth = settings.DeepWaterDepth,
            .AbsoluteMaxSlopeDegrees = settings.AbsoluteMaxSlopeDegrees,
        };
    }

    Core::Asset::CookedNavBakeSettings ToCookedNavBakeSettings(const NavBakeSettings& settings)
    {
        return {
            .MaxWalkableSlopeDegrees = settings.MaxWalkableSlopeDegrees,
            .CliffStepHeight = settings.CliffStepHeight,
            .ShallowWaterDepth = settings.ShallowWaterDepth,
            .DeepWaterDepth = settings.DeepWaterDepth,
            .AbsoluteMaxSlopeDegrees = settings.AbsoluteMaxSlopeDegrees,
        };
    }

    Core::Asset::CookedNavWriteStatus WriteNavTilesToCookedNav(Core::Container::Span<const NavTile> tiles,
        uint64_t sourceTerrainHash, const NavBakeSettings& settings, Core::Container::VariableArray<uint8_t>& outBytes)
    {
        using Status = Core::Asset::CookedNavWriteStatus;
        if (tiles.empty())
        {
            outBytes.clear();
            return Status::NoTiles;
        }
        if (tiles.size() > UINT32_MAX)
        {
            outBytes.clear();
            return Status::IntegerOverflow;
        }

        const NavGridDesc& grid = tiles.front().Grid;
        Core::Asset::CookedNavWriteDesc desc;
        desc.SourceTerrainHash = sourceTerrainHash;
        desc.OriginX = static_cast<double>(grid.OriginX);
        desc.OriginZ = static_cast<double>(grid.OriginZ);
        desc.CellSize = grid.CellSize;
        desc.TileCells = grid.TileCells;
        desc.Bake = ToCookedNavBakeSettings(settings);
        desc.Tiles.reserve(tiles.size());
        for (const NavTile& tile : tiles)
        {
            if (!tile.IsConsistent() || tile.Grid.OriginX != grid.OriginX || tile.Grid.OriginZ != grid.OriginZ ||
                tile.Grid.CellSize != grid.CellSize || tile.Grid.TileCells != grid.TileCells)
            {
                outBytes.clear();
                return Status::InvalidGrid;
            }
            desc.Tiles.push_back({
                .TileX = tile.Coord.X,
                .TileZ = tile.Coord.Z,
                .Layer = tile.Coord.Layer,
                .RegionCount = tile.RegionCount,
                .Height = tile.Height,
                .Flags = tile.Flags,
                .SlopeQ = tile.SlopeQ,
                .ClearanceQ = tile.ClearanceQ,
                .GrassQ = tile.GrassQ,
                .Region = tile.Region,
                .DirectionalClearanceQ = tile.DirectionalClearanceQ,
            });
        }
        return Core::Asset::WriteCookedNav(desc, outBytes);
    }

    bool ReadNavTileFromCookedNav(const Core::Asset::CookedNavData& nav, uint32_t tileIndex, NavTile& outTile)
    {
        constexpr double maxOrigin = (std::numeric_limits<float>::max)();
        if (tileIndex >= nav.Tiles.size() || !(std::abs(nav.OriginX) <= maxOrigin && std::abs(nav.OriginZ) <= maxOrigin))
        {
            return false;
        }
        const NavGridDesc grid{static_cast<float>(nav.OriginX), static_cast<float>(nav.OriginZ), nav.CellSize, nav.TileCells};
        if (!grid.IsValid())
        {
            return false;
        }

        const auto& record = nav.Tiles[tileIndex];
        NavTile tile;
        tile.Reset({record.TileX, record.TileZ, record.Layer}, grid);
        using Channel = Core::Asset::CookedNavChannel;
        if (!CopyChannel(nav, tileIndex, Channel::Height, tile.Height) ||
            !CopyChannel(nav, tileIndex, Channel::Flags, tile.Flags) ||
            !CopyChannel(nav, tileIndex, Channel::SlopeQ, tile.SlopeQ) ||
            !CopyChannel(nav, tileIndex, Channel::ClearanceQ, tile.ClearanceQ) ||
            !CopyChannel(nav, tileIndex, Channel::GrassQ, tile.GrassQ) ||
            !CopyChannel(nav, tileIndex, Channel::Region, tile.Region))
        {
            return false;
        }
        tile.RegionCount = record.RegionCount;
        if (nav.bHasDirectionalSlope)
        {
            const auto clearance = nav.GetChannelBytes(tileIndex, Channel::DirectionalClearanceQ);
            if (clearance.size() != tile.ClearanceQ.size())
            {
                return false;
            }
            // 隣のタイルの急斜面によって、このタイルに印がなくても余裕が変わる。
            if (!std::equal(clearance.begin(), clearance.end(), tile.ClearanceQ.begin()))
            {
                tile.DirectionalClearanceQ.assign(clearance.begin(), clearance.end());
            }
            if (!LabelDirectionalRegions(tile))
            {
                return false;
            }
        }
        if (!tile.IsConsistent())
        {
            return false;
        }
        outTile = std::move(tile);
        return true;
    }
} // namespace NorvesLib::Modules::AI
