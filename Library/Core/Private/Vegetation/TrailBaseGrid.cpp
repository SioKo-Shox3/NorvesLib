// 近景の踏み跡の起点を集め、強さと消えにくさを同じ位置で補間する。
#include "Vegetation/TrailBaseGrid.h"

#include "TerrainLayerSamples.h"

#include <bit>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        uint64_t ComputeContentHash(const TrailBaseGrid& grid)
        {
            using namespace Asset::CookedTextureFormatV0;
            uint64_t hash = Fnv1a64OffsetBasis;
            // 数値は下位バイトから順に読み、実行環境のバイト順に依存しないようにする。
            const auto appendLittleEndian = [&hash](auto bits)
            {
                for (size_t i = 0; i < sizeof(bits); ++i)
                {
                    hash ^= static_cast<uint8_t>(bits);
                    hash *= Fnv1a64Prime;
                    bits >>= 8;
                }
            };
            appendLittleEndian(std::bit_cast<uint64_t>(grid.OriginX));
            appendLittleEndian(std::bit_cast<uint64_t>(grid.OriginZ));
            appendLittleEndian(std::bit_cast<uint64_t>(grid.Spacing));
            appendLittleEndian(grid.Columns);
            appendLittleEndian(grid.Rows);
            for (uint8_t byte : grid.Samples)
            {
                hash ^= byte;
                hash *= Fnv1a64Prime;
            }
            return hash;
        }
    }

    TrailBaseSample TrailBaseGrid::Sample(double x, double z) const
    {
        TerrainLayerSamples::Corners corners;
        if (!TerrainLayerSamples::FindCorners(*this, x, z, TerrainLayerSamples::Trail.BytesPerPixel, corners))
        {
            return {};
        }
        return {corners.Interpolate(0), corners.Interpolate(1)};
    }

    bool BuildTrailBaseGrid(const Asset::CookedTerrainData& terrain, TrailBaseGrid& out, const char*& outError)
    {
        out.ContentHash = 0;
        if (!TerrainLayerSamples::BuildGrid(terrain, TerrainLayerSamples::Trail, out, outError))
        {
            return false;
        }
        if (!out.Samples.empty())
        {
            out.ContentHash = ComputeContentHash(out);
        }
        return true;
    }
} // namespace NorvesLib::Core::Vegetation
