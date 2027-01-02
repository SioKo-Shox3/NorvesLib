// 空の遮蔽クリップマップの更新範囲を求め、計算シェーダーを記録する。
#include "Rendering/SkyOcclusionMapPass.h"

#include "Logging/LogMacros.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/GrassFieldRenderData.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderExtension/RenderExtensionData.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/WorldFieldTypes.h"
#include "RHI/ICommandList.h"
#include "RHI/IDevice.h"
#include "RHI/ITexture.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr int64_t kTileSize = 8;
        constexpr int64_t kCoordinateLimit = int64_t{1} << 50;
        // Vulkan が保証する X 方向のワークグループ数を超えないように分割する。
        constexpr uint32_t kMaxDispatchTiles = 65535u;

        struct Rect
        {
            int64_t MinX = 0;
            int64_t MinZ = 0;
            int64_t MaxX = 0;
            int64_t MaxZ = 0;
        };

        struct WorldBounds
        {
            double MinX = 0.0;
            double MinZ = 0.0;
            double MaxX = 0.0;
            double MaxZ = 0.0;
        };

        struct TileGrid
        {
            Rect Window;
            int64_t MinTileX = 0;
            int64_t MinTileZ = 0;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            Container::VariableArray<uint8_t> Splat;
            Container::VariableArray<uint8_t> Integrate;
            Container::VariableArray<Rect> SplatRects;
            // 動く遮蔽物と踏み倒しは段 0 だけで積分範囲を求める。
            Container::VariableArray<Rect> FineSplatRects;
        };

        struct BinnedOccluder
        {
            WorldBounds Bounds;
            uint32_t PackedIndex = 0u;
            float Opacity = 0.0f;
        };

        struct TileIndexEntry
        {
            int32_t TileX = 0;
            int32_t TileZ = 0;
            size_t WorkIndex = 0u;
        };

        struct LevelTileIndex
        {
            Container::VariableArray<TileIndexEntry> Entries;
            // 索引に存在するタイル座標の最小値と最大値（両端を含む）。
            Rect Bounds;
        };

        int64_t FloorDivTile(int64_t value)
        {
            const int64_t quotient = value / kTileSize;
            return quotient - (value % kTileSize < 0 ? 1 : 0);
        }

        int64_t FloorCoordinate(double value)
        {
            return static_cast<int64_t>(std::floor(std::clamp(
                value, -static_cast<double>(kCoordinateLimit), static_cast<double>(kCoordinateLimit))));
        }

        int64_t CeilCoordinate(double value)
        {
            return static_cast<int64_t>(std::ceil(std::clamp(
                value, -static_cast<double>(kCoordinateLimit), static_cast<double>(kCoordinateLimit))));
        }

        // Vulkan では丸めの向きが決まらないため、単精度の丸め 1 回につき 1 目盛り（絶対値の 2^-23 倍）を見込む。
        // 写し込みの座標と UV 変換（定数を含む）も、積分の標本位置の計算（除算は最大 2.5 目盛り）も
        // 約 7 回分の誤差があるため、余裕を取って 8 回分とする。
        double FloatRoundingErrorMeters(double maxAbsMeters)
        {
            return maxAbsMeters * 8.0 / (1u << 23);
        }

        Rect Intersect(const Rect& lhs, const Rect& rhs)
        {
            return {std::max(lhs.MinX, rhs.MinX), std::max(lhs.MinZ, rhs.MinZ),
                    std::min(lhs.MaxX, rhs.MaxX), std::min(lhs.MaxZ, rhs.MaxZ)};
        }

        bool IsEmpty(const Rect& rect)
        {
            return rect.MinX >= rect.MaxX || rect.MinZ >= rect.MaxZ;
        }

        Rect Expand(const Rect& rect, int64_t margin)
        {
            return {rect.MinX - margin, rect.MinZ - margin,
                    rect.MaxX + margin, rect.MaxZ + margin};
        }

        TileGrid MakeTileGrid(int32_t originX, int32_t originZ, uint32_t resolution)
        {
            TileGrid grid;
            grid.Window = {originX, originZ, static_cast<int64_t>(originX) + resolution,
                           static_cast<int64_t>(originZ) + resolution};
            grid.MinTileX = FloorDivTile(grid.Window.MinX);
            grid.MinTileZ = FloorDivTile(grid.Window.MinZ);
            grid.Width = static_cast<uint32_t>(FloorDivTile(grid.Window.MaxX - 1) - grid.MinTileX + 1);
            grid.Height = static_cast<uint32_t>(FloorDivTile(grid.Window.MaxZ - 1) - grid.MinTileZ + 1);
            const size_t count = static_cast<size_t>(grid.Width) * grid.Height;
            grid.Splat.resize(count, 0u);
            grid.Integrate.resize(count, 0u);
            return grid;
        }

        void MarkTiles(TileGrid& grid, const Rect& bounds, Container::VariableArray<uint8_t>& mask)
        {
            const Rect clipped = Intersect(grid.Window, bounds);
            if (IsEmpty(clipped))
            {
                return;
            }
            const int64_t x0 = FloorDivTile(clipped.MinX) - grid.MinTileX;
            const int64_t z0 = FloorDivTile(clipped.MinZ) - grid.MinTileZ;
            const int64_t x1 = FloorDivTile(clipped.MaxX - 1) - grid.MinTileX;
            const int64_t z1 = FloorDivTile(clipped.MaxZ - 1) - grid.MinTileZ;
            for (int64_t z = z0; z <= z1; ++z)
            {
                for (int64_t x = x0; x <= x1; ++x)
                {
                    mask[static_cast<size_t>(z) * grid.Width + static_cast<size_t>(x)] = 1u;
                }
            }
        }

        void AddSplatRect(TileGrid& grid, const Rect& bounds, bool bFineOnly = false)
        {
            const Rect clipped = Intersect(grid.Window, bounds);
            if (!IsEmpty(clipped))
            {
                (bFineOnly ? grid.FineSplatRects : grid.SplatRects).push_back(clipped);
                MarkTiles(grid, clipped, grid.Splat);
            }
        }

        void AddExposedWindow(TileGrid& grid, const Rect& previous)
        {
            const Rect& window = grid.Window;
            AddSplatRect(grid, {window.MinX, window.MinZ, previous.MinX, window.MaxZ});
            AddSplatRect(grid, {previous.MaxX, window.MinZ, window.MaxX, window.MaxZ});
            AddSplatRect(grid, {window.MinX, window.MinZ, window.MaxX, previous.MinZ});
            AddSplatRect(grid, {window.MinX, previous.MaxZ, window.MaxX, window.MaxZ});
        }

        WorldBounds GetBounds(const SkyOccluderProxy& proxy)
        {
            WorldBounds bounds;
            GetSkyOccluderHorizontalBounds(proxy, bounds.MinX, bounds.MinZ, bounds.MaxX, bounds.MaxZ);
            return bounds;
        }

        void AddOccluderBoundsRect(TileGrid& grid, const WorldBounds& bounds, float texelMeters,
                                   bool bFineOnly = false)
        {
            const double scale = static_cast<double>(texelMeters);
            AddSplatRect(grid, {FloorCoordinate(bounds.MinX / scale) - 1,
                                FloorCoordinate(bounds.MinZ / scale) - 1,
                                FloorCoordinate(bounds.MaxX / scale) + 2,
                                FloorCoordinate(bounds.MaxZ / scale) + 2}, bFineOnly);
        }

        void AddUndergrowthRects(TileGrid* grids, const float* texelMeters, uint32_t levelCount,
                                 const SkyOcclusionFieldLayout& layout,
                                 const Container::VariableArray<RHI::TextureRegionCopy>& regions)
        {
            const double scale = layout.TexelMeters;
            const double originX = layout.OriginX;
            const double originZ = layout.OriginZ;
            // 線形補間のための入力 1 点分に、各軸で最も遠い端の丸め誤差を加える。
            const double errorX = FloatRoundingErrorMeters(
                std::max(std::abs(originX), std::abs(originX + layout.Width * scale)));
            const double errorZ = FloatRoundingErrorMeters(
                std::max(std::abs(originZ), std::abs(originZ + layout.Height * scale)));
            for (size_t i = 0; i < regions.size();)
            {
                // 転送順は行優先。同じ行で隣り合う区画をまとめる。
                const auto& first = regions[i++];
                uint32_t endX = first.OffsetX + first.Width;
                while (i < regions.size() && regions[i].OffsetY == first.OffsetY && regions[i].OffsetX == endX)
                {
                    endX += regions[i++].Width;
                }
                const WorldBounds bounds{
                    originX + (first.OffsetX - 1.0) * scale - errorX,
                    originZ + (first.OffsetY - 1.0) * scale - errorZ,
                    originX + (endX + 1.0) * scale + errorX,
                    originZ + (first.OffsetY + first.Height + 1.0) * scale + errorZ};
                for (uint32_t level = 0; level < levelCount; ++level)
                {
                    AddOccluderBoundsRect(grids[level], bounds, texelMeters[level], false);
                }
            }
        }

        void AddOccluderRect(TileGrid& grid, const SkyOccluderProxy& proxy, float texelMeters,
                             bool bFineOnly = false)
        {
            if (!IsValidSkyOccluderProxy(proxy))
            {
                return;
            }
            AddOccluderBoundsRect(grid, GetBounds(proxy), texelMeters, bFineOnly);
        }

        void AddFlattenInteractorRects(TileGrid& grid, float texelMeters,
                                       const Container::VariableArray<WorldFieldInteractor>* snapshot)
        {
            if (!snapshot || snapshot->empty())
            {
                return;
            }
            Container::VariableArray<WorldFieldInteractor> interactors;
            SanitizeWorldFieldInteractors(
                Container::Span<const WorldFieldInteractor>(snapshot->data(), snapshot->size()), interactors);
            for (const WorldFieldInteractor& interactor : interactors)
            {
                if ((interactor.ChannelMask & WorldFieldChannelFlatten) == 0u)
                {
                    continue;
                }
                const double radius = std::max(interactor.Radius, interactor.PrevRadius);
                const double minX = std::min(std::min(interactor.P0[0], interactor.P1[0]),
                                             std::min(interactor.PrevP0[0], interactor.PrevP1[0]));
                const double minZ = std::min(std::min(interactor.P0[2], interactor.P1[2]),
                                             std::min(interactor.PrevP0[2], interactor.PrevP1[2]));
                const double maxX = std::max(std::max(interactor.P0[0], interactor.P1[0]),
                                             std::max(interactor.PrevP0[0], interactor.PrevP1[0]));
                const double maxZ = std::max(std::max(interactor.P0[2], interactor.P1[2]),
                                             std::max(interactor.PrevP0[2], interactor.PrevP1[2]));
                AddOccluderBoundsRect(grid, {minX - radius, minZ - radius, maxX + radius, maxZ + radius},
                                      texelMeters, true);
            }
            // 交差体の外で戻る踏み跡は、別の理由で写し直されるまで古い値が残る。
        }

        void AddChangedOccluders(TileGrid& grid, float texelMeters,
                                 const Container::VariableArray<SkyOccluderProxy>& previous,
                                 const Container::VariableArray<SkyOccluderProxy>& current)
        {
            const size_t count = std::max(previous.size(), current.size());
            for (size_t index = 0u; index < count; ++index)
            {
                const bool bHadPrevious = index < previous.size();
                const bool bHasCurrent = index < current.size();
                if (bHadPrevious && bHasCurrent &&
                    AreEqualSkyOccluderProxy(previous[index], current[index]))
                {
                    continue;
                }
                if (bHadPrevious)
                {
                    AddOccluderRect(grid, previous[index], texelMeters);
                }
                if (bHasCurrent)
                {
                    AddOccluderRect(grid, current[index], texelMeters);
                }
            }
        }

        void AddChangedChunkRanges(TileGrid& grid, float texelMeters,
                                   const Container::VariableArray<SkyOccluderChunkRange>& previous,
                                   Container::Span<const SkyOccluderChunkRange> current)
        {
            const auto addRange = [&](const SkyOccluderChunkRange& range)
            {
                AddOccluderBoundsRect(grid, {range.MinX, range.MinZ, range.MaxX, range.MaxZ}, texelMeters);
            };
            size_t previousIndex = 0u;
            size_t currentIndex = 0u;
            while (previousIndex < previous.size() || currentIndex < current.size())
            {
                if (currentIndex == current.size() ||
                    (previousIndex < previous.size() &&
                     previous[previousIndex].ChunkKey < current[currentIndex].ChunkKey))
                {
                    addRange(previous[previousIndex++]);
                }
                else if (previousIndex == previous.size() ||
                         current[currentIndex].ChunkKey < previous[previousIndex].ChunkKey)
                {
                    addRange(current[currentIndex++]);
                }
                else
                {
                    if (previous[previousIndex].Revision != current[currentIndex].Revision)
                    {
                        addRange(previous[previousIndex]);
                        addRange(current[currentIndex]);
                    }
                    ++previousIndex;
                    ++currentIndex;
                }
            }
        }

        void AddWindowBands(TileGrid& grid, const Rect& previous, float texelMeters,
                            float reachMeters, bool bCoarsest, float maxHorizonMeters)
        {
            const int64_t dx = grid.Window.MinX - previous.MinX;
            const int64_t dz = grid.Window.MinZ - previous.MinZ;
            const double distance = bCoarsest ? maxHorizonMeters : reachMeters;
            const int64_t reach = CeilCoordinate(distance / texelMeters) + 1;
            if (dx != 0)
            {
                const int64_t width = reach + std::abs(dx);
                MarkTiles(grid, {grid.Window.MinX, grid.Window.MinZ,
                                 grid.Window.MinX + width, grid.Window.MaxZ}, grid.Integrate);
                MarkTiles(grid, {grid.Window.MaxX - width, grid.Window.MinZ,
                                 grid.Window.MaxX, grid.Window.MaxZ}, grid.Integrate);
            }
            if (dz != 0)
            {
                const int64_t width = reach + std::abs(dz);
                MarkTiles(grid, {grid.Window.MinX, grid.Window.MinZ,
                                 grid.Window.MaxX, grid.Window.MinZ + width}, grid.Integrate);
                MarkTiles(grid, {grid.Window.MinX, grid.Window.MaxZ - width,
                                 grid.Window.MaxX, grid.Window.MaxZ}, grid.Integrate);
            }
        }

        Rect GetWrittenSplatRect(const TileGrid& grid, const Rect& rect)
        {
            const Rect written = {FloorDivTile(rect.MinX) * kTileSize,
                                  FloorDivTile(rect.MinZ) * kTileSize,
                                  (FloorDivTile(rect.MaxX - 1) + 1) * kTileSize,
                                  (FloorDivTile(rect.MaxZ - 1) + 1) * kTileSize};
            return Intersect(written, grid.Window);
        }

        void AddIntegrationFromSplat(TileGrid* grids, const float* texelMeters,
                                     uint32_t levelCount, float maxHorizonMeters,
                                     const size_t* undergrowthRectBegin)
        {
            for (uint32_t source = 0u; source < levelCount; ++source)
            {
                for (size_t index = 0u; index < grids[source].SplatRects.size(); ++index)
                {
                    const Rect& rect = grids[source].SplatRects[index];
                    // タイル境界まで広げた実際の書き込みを、標本し得る他の段にも反映する。
                    const Rect clipped = GetWrittenSplatRect(grids[source], rect);
                    for (uint32_t target = 0u; target < levelCount; ++target)
                    {
                        const double ratio = static_cast<double>(texelMeters[source]) / texelMeters[target];
                        const Rect projected = {FloorCoordinate(clipped.MinX * ratio),
                                                FloorCoordinate(clipped.MinZ * ratio),
                                                CeilCoordinate(clipped.MaxX * ratio),
                                                CeilCoordinate(clipped.MaxZ * ratio)};
                        const int64_t margin = CeilCoordinate(
                            static_cast<double>(maxHorizonMeters) / texelMeters[target]) + 1;
                        // 散布の遮蔽物と窓の移動の矩形は、水平線までの距離の分だけ広げる。
                        if (index < undergrowthRectBegin[source])
                        {
                            MarkTiles(grids[target], Expand(projected, margin), grids[target].Integrate);
                            continue;
                        }
                        // 丸め誤差の余白は、下草が追加した矩形にだけ使う。
                        const double scale = texelMeters[target];
                        const double farX =
                            std::max(std::abs(projected.MinX), std::abs(projected.MaxX)) * scale + maxHorizonMeters;
                        const double farZ =
                            std::max(std::abs(projected.MinZ), std::abs(projected.MaxZ)) * scale + maxHorizonMeters;
                        // 点の中心から数えると +1 に半点の余裕があるため、誤差の端数は切り捨てる。
                        const int64_t marginX = margin + FloorCoordinate(FloatRoundingErrorMeters(farX) / scale);
                        const int64_t marginZ = margin + FloorCoordinate(FloatRoundingErrorMeters(farZ) / scale);
                        const Rect expanded = {projected.MinX - marginX, projected.MinZ - marginZ,
                                               projected.MaxX + marginX, projected.MaxZ + marginZ};
                        MarkTiles(grids[target], expanded, grids[target].Integrate);
                    }
                }
            }
        }

        void AddFineIntegrationFromSplat(TileGrid& grid, float texelMeters, float reachMeters)
        {
            const int64_t margin = CeilCoordinate(static_cast<double>(reachMeters) / texelMeters) + 1;
            for (const Rect& rect : grid.FineSplatRects)
            {
                MarkTiles(grid, Expand(GetWrittenSplatRect(grid, rect), margin), grid.Integrate);
            }
        }

        void CollectTiles(const TileGrid& grid, uint32_t level,
                          const Container::VariableArray<uint8_t>& mask,
                          Container::VariableArray<SkyOcclusionWorkTile>& out)
        {
            for (uint32_t z = 0u; z < grid.Height; ++z)
            {
                for (uint32_t x = 0u; x < grid.Width; ++x)
                {
                    if (mask[static_cast<size_t>(z) * grid.Width + x] != 0u)
                    {
                        out.push_back({static_cast<int32_t>(grid.MinTileX + x),
                                       static_cast<int32_t>(grid.MinTileZ + z), level, 0u});
                    }
                }
            }
        }

        bool BuildBins(Container::VariableArray<SkyOcclusionWorkTile>& tiles,
                       const Container::VariableArray<SkyOccluderProxy>& input,
                       const float* texelMeters,
                       Container::VariableArray<SkyOccluderProxy>& packed,
                       Container::VariableArray<uint32_t>& indices,
                       uint64_t maxStorageBytes)
        {
            Container::VariableArray<BinnedOccluder> sorted;
            for (const SkyOccluderProxy& proxy : input)
            {
                if (IsValidSkyOccluderProxy(proxy))
                {
                    if (packed.size() >= maxStorageBytes / sizeof(SkyOccluderProxy))
                    {
                        return false;
                    }
                    const uint32_t packedIndex = static_cast<uint32_t>(packed.size());
                    packed.push_back(proxy);
                    sorted.push_back({GetBounds(proxy), packedIndex, std::clamp(proxy.Opacity, 0.0f, 1.0f)});
                }
            }
            std::sort(sorted.begin(), sorted.end(), [](const BinnedOccluder& lhs, const BinnedOccluder& rhs)
            {
                return lhs.Opacity != rhs.Opacity ? lhs.Opacity < rhs.Opacity : lhs.PackedIndex < rhs.PackedIndex;
            });
            const uint64_t maxIndexWords = maxStorageBytes / sizeof(uint32_t);
            if (indices.size() > maxIndexWords || tiles.size() > maxIndexWords - indices.size())
            {
                return false;
            }
            uint64_t indexWordCount = indices.size() + tiles.size();
            LevelTileIndex levels[SkyOcclusionMaxLevelCount];
            Container::VariableArray<Container::VariableArray<uint32_t>> tileIndices(tiles.size());
            const auto tileLess = [](const TileIndexEntry& lhs, const TileIndexEntry& rhs)
            {
                return lhs.TileZ != rhs.TileZ ? lhs.TileZ < rhs.TileZ : lhs.TileX < rhs.TileX;
            };
            for (size_t workIndex = 0u; workIndex < tiles.size(); ++workIndex)
            {
                const SkyOcclusionWorkTile& tile = tiles[workIndex];
                LevelTileIndex& level = levels[tile.Level];
                if (level.Entries.empty())
                {
                    level.Bounds = {tile.TileX, tile.TileZ, tile.TileX, tile.TileZ};
                }
                level.Bounds.MinX = std::min<int64_t>(level.Bounds.MinX, tile.TileX);
                level.Bounds.MinZ = std::min<int64_t>(level.Bounds.MinZ, tile.TileZ);
                level.Bounds.MaxX = std::max<int64_t>(level.Bounds.MaxX, tile.TileX);
                level.Bounds.MaxZ = std::max<int64_t>(level.Bounds.MaxZ, tile.TileZ);
                level.Entries.push_back({tile.TileX, tile.TileZ, workIndex});
            }
            for (LevelTileIndex& level : levels)
            {
                std::sort(level.Entries.begin(), level.Entries.end(), tileLess);
            }
            // 遮蔽物を従来と同じ順に配ることで、各タイルの添字列の順序も保つ。
            for (const BinnedOccluder& item : sorted)
            {
                const uint32_t levelCount = IsSkyOccluderDynamic(packed[item.PackedIndex])
                    ? 1u : SkyOcclusionMaxLevelCount;
                for (uint32_t levelIndex = 0u; levelIndex < levelCount; ++levelIndex)
                {
                    const LevelTileIndex& level = levels[levelIndex];
                    if (level.Entries.empty())
                    {
                        continue;
                    }
                    const double scale = texelMeters[levelIndex];
                    const double tileMeters = kTileSize * scale;
                    // 境界で接するタイルと除算の丸めを含め、候補を一周広く取る。
                    const int64_t x0 = std::max(level.Bounds.MinX, FloorCoordinate(item.Bounds.MinX / tileMeters) - 1);
                    const int64_t z0 = std::max(level.Bounds.MinZ, FloorCoordinate(item.Bounds.MinZ / tileMeters) - 1);
                    const int64_t x1 = std::min(level.Bounds.MaxX, FloorCoordinate(item.Bounds.MaxX / tileMeters) + 1);
                    const int64_t z1 = std::min(level.Bounds.MaxZ, FloorCoordinate(item.Bounds.MaxZ / tileMeters) + 1);
                    if (x0 > x1 || z0 > z1)
                    {
                        continue;
                    }
                    for (int64_t z = z0; z <= z1; ++z)
                    {
                        const TileIndexEntry key{static_cast<int32_t>(x0), static_cast<int32_t>(z), 0u};
                        auto entry = std::lower_bound(level.Entries.begin(), level.Entries.end(), key, tileLess);
                        for (; entry != level.Entries.end() && entry->TileZ == z && entry->TileX <= x1; ++entry)
                        {
                            const double minX = static_cast<double>(entry->TileX) * kTileSize * scale;
                            const double minZ = static_cast<double>(entry->TileZ) * kTileSize * scale;
                            const double maxX = (static_cast<double>(entry->TileX) * kTileSize + kTileSize) * scale;
                            const double maxZ = (static_cast<double>(entry->TileZ) * kTileSize + kTileSize) * scale;
                            if (item.Bounds.MaxX >= minX && item.Bounds.MinX <= maxX &&
                                item.Bounds.MaxZ >= minZ && item.Bounds.MinZ <= maxZ)
                            {
                                if (indexWordCount >= maxIndexWords)
                                {
                                    return false;
                                }
                                tileIndices[entry->WorkIndex].push_back(item.PackedIndex);
                                ++indexWordCount;
                            }
                        }
                    }
                }
            }
            indices.reserve(static_cast<size_t>(indexWordCount));
            for (size_t workIndex = 0u; workIndex < tiles.size(); ++workIndex)
            {
                tiles[workIndex].ListOffset = static_cast<uint32_t>(indices.size());
                const Container::VariableArray<uint32_t>& bin = tileIndices[workIndex];
                indices.push_back(static_cast<uint32_t>(bin.size()));
                indices.insert(indices.end(), bin.begin(), bin.end());
            }
            return true;
        }

        bool NeedsFullRebuild(const SkyOcclusionParameters& previous, const SkyOcclusionParameters& current)
        {
            return previous.GroundHeightMeters != current.GroundHeightMeters ||
                   previous.ReceiverHeightMeters != current.ReceiverHeightMeters ||
                   previous.LevelCount != current.LevelCount ||
                   previous.BaseTexelMeters != current.BaseTexelMeters ||
                   previous.Resolution != current.Resolution ||
                   previous.MaxHorizonMeters != current.MaxHorizonMeters;
        }

        bool AreGroundLayoutsEqual(const SkyOcclusionFieldLayout& lhs, const SkyOcclusionFieldLayout& rhs)
        {
            return lhs.OriginX == rhs.OriginX && lhs.OriginZ == rhs.OriginZ &&
                   lhs.TexelMeters == rhs.TexelMeters && lhs.Width == rhs.Width && lhs.Height == rhs.Height &&
                   lhs.Reserved[0] == rhs.Reserved[0] && lhs.Reserved[1] == rhs.Reserved[1] &&
                   lhs.Reserved[2] == rhs.Reserved[2];
        }

        bool IsAnchorRepresentable(const SkyOcclusionParameters& parameters, float x, float z)
        {
            if (!std::isfinite(x) || !std::isfinite(z))
            {
                return false;
            }
            const double minimum = static_cast<double>(std::numeric_limits<int32_t>::min()) + 16.0;
            const double maximum = static_cast<double>(std::numeric_limits<int32_t>::max()) - parameters.Resolution - 16.0;
            for (uint32_t level = 0u; level < parameters.LevelCount; ++level)
            {
                const double scale = GetSkyOcclusionLevelTexelMeters(parameters, level);
                const double ox = std::floor(static_cast<double>(x) / scale) - parameters.Resolution / 2u;
                const double oz = std::floor(static_cast<double>(z) / scale) - parameters.Resolution / 2u;
                if (ox < minimum || ox > maximum || oz < minimum || oz > maximum)
                {
                    return false;
                }
            }
            return true;
        }

        RHI::DescriptorSetDesc MakeLayout(bool bSplat)
        {
            RHI::DescriptorSetDesc desc;
            for (uint32_t binding = 0u; binding < 5u; ++binding)
            {
                RHI::DescriptorBinding entry;
                entry.binding = binding;
                entry.stages = RHI::ShaderStage::Compute;
                entry.type = binding == 0u ? RHI::ResourceBindType::ConstantBuffer :
                             (bSplat ? binding < 4u : binding == 1u)
                                 ? RHI::ResourceBindType::StructuredBuffer : RHI::ResourceBindType::RWTexture;
                desc.bindings.push_back(entry);
            }
            for (uint32_t binding = 5u; binding < (bSplat ? 9u : 6u); ++binding)
            {
                RHI::DescriptorBinding entry;
                entry.binding = binding;
                entry.type = bSplat && binding < 8u
                    ? RHI::ResourceBindType::CombinedImageSampler : RHI::ResourceBindType::RWTexture;
                entry.stages = RHI::ShaderStage::Compute;
                desc.bindings.push_back(entry);
            }
            return desc;
        }

        RHI::ResourceState GetTextureState(const ViewRenderContext& context, const RHI::TexturePtr& texture)
        {
            switch (context.CommandList->GetTextureLayout(texture.get()))
            {
            case RHI::TextureLayout::ShaderReadOnly:
                return RHI::ResourceState::ShaderResource;
            case RHI::TextureLayout::General:
                return RHI::ResourceState::UnorderedAccess;
            case RHI::TextureLayout::TransferSource:
                return RHI::ResourceState::CopySource;
            case RHI::TextureLayout::TransferDest:
                return RHI::ResourceState::CopyDest;
            default:
                return RHI::ResourceState::Undefined;
            }
        }

        void BindStorage(const RHI::DescriptorSetPtr& set, uint32_t binding,
                         const FrameUploadAllocation& allocation)
        {
            set->BindStorageBuffer(binding, allocation.Buffer, allocation.GetOffset32(), allocation.GetSize32());
        }
    } // 無名名前空間

    float GetSkyOcclusionLevelTexelMeters(const SkyOcclusionParameters& params, uint32_t level)
    {
        float width = params.BaseTexelMeters;
        for (uint32_t index = 0u; index < level; ++index)
        {
            width *= 4.0f;
        }
        return width;
    }

    void ComputeSkyOcclusionWindowOrigin(const SkyOcclusionParameters& params, uint32_t level,
                                         float anchorX, float anchorZ, int32_t& outX, int32_t& outZ)
    {
        const double width = GetSkyOcclusionLevelTexelMeters(params, level);
        const double minimum = static_cast<double>(std::numeric_limits<int32_t>::min()) + 16.0;
        const double maximum = static_cast<double>(std::numeric_limits<int32_t>::max()) - params.Resolution - 16.0;
        const auto origin = [&](float anchor)
        {
            const double value = std::floor(static_cast<double>(anchor) / width) - params.Resolution / 2u;
            return static_cast<int32_t>(std::clamp(value, minimum, maximum));
        };
        outX = origin(anchorX);
        outZ = origin(anchorZ);
    }

    uint32_t WrapSkyOcclusionTexel(int32_t worldTexel, uint32_t resolution)
    {
        if (resolution == 0u)
        {
            return 0u;
        }
        const int64_t remainder = static_cast<int64_t>(worldTexel) % resolution;
        return static_cast<uint32_t>(remainder < 0 ? remainder + resolution : remainder);
    }

    float GetSkyOcclusionOwnLevelReach(const SkyOcclusionParameters& params, uint32_t level)
    {
        return static_cast<float>(params.Resolution) * GetSkyOcclusionLevelTexelMeters(params, level) / 8.0f;
    }

    SkyOcclusionMapPass::SkyOcclusionMapPass(const SkyOcclusionMapPassSettings& settings)
        : m_Settings(settings)
    {
    }

    SkyOcclusionMapPass::~SkyOcclusionMapPass()
    {
        Shutdown();
    }

    bool SkyOcclusionMapPass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr)
        {
            return false;
        }
        try
        {
            m_Device = context.Device;
            const RHI::DescriptorSetDesc splatLayout = MakeLayout(true);
            const RHI::DescriptorSetDesc integrateLayout = MakeLayout(false);
            m_SplatShader = context.ShaderMgr->LoadShader("SkyOcclusion/Splat.comp", RHI::ShaderStage::Compute);
            m_IntegrateShader = context.ShaderMgr->LoadShader("SkyOcclusion/Integrate.comp", RHI::ShaderStage::Compute);
            m_SplatDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(splatLayout);
            m_IntegrateDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(integrateLayout);
            if (m_SplatShader && m_IntegrateShader && m_SplatDescriptorSetLayout && m_IntegrateDescriptorSetLayout)
            {
                RHI::ComputePipelineDesc desc;
                desc.computeShader = m_SplatShader;
                desc.descriptorSetLayouts.push_back(splatLayout);
                m_SplatPipeline = m_Device->CreateComputePipeline(desc);
                desc.computeShader = m_IntegrateShader;
                desc.descriptorSetLayouts.clear();
                desc.descriptorSetLayouts.push_back(integrateLayout);
                m_IntegratePipeline = m_Device->CreateComputePipeline(desc);
                RHI::SamplerDesc samplerDesc;
                samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
                samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
                samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
                m_Sampler = m_Device->CreateSampler(samplerDesc);
                samplerDesc.filterMin = RHI::FilterMode::Linear;
                samplerDesc.filterMag = RHI::FilterMode::Linear;
                m_GroundSampler = m_Device->CreateSampler(samplerDesc);
            }
            m_bInitialized = m_SplatPipeline && m_IntegratePipeline && m_Sampler && m_GroundSampler;
        }
        catch (const std::exception&)
        {
            m_bInitialized = false;
        }
        if (!m_bInitialized)
        {
            NORVES_LOG_WARNING("SkyOcclusionMapPass", "空の遮蔽パスの初期化に失敗しました");
            Shutdown();
            return false;
        }
        return true;
    }

    void SkyOcclusionMapPass::Shutdown()
    {
        m_SplatDispatches.clear();
        m_IntegrateDispatches.clear();
        m_LastOccluders.clear();
        m_PreparedOccluders.clear();
        m_LastDynamicOccluders.clear();
        m_PreparedDynamicOccluders.clear();
        m_LastChunkRanges.clear();
        m_PreparedChunkRanges.clear();
        m_PreparedGroundUpload = {};
        m_PreparedUndergrowthRegions.clear();
        m_PreparedUndergrowthUpload = {};
        m_PreparedEmptyUndergrowthUpload = {};
        m_UndergrowthInputTexture.reset();
        m_EmptyUndergrowthTexture.reset();
        m_PreparedUndergrowthTexture.reset();
        m_UndergrowthTexture.reset();
        m_GroundTexture.reset();
        m_EmptyGroundTexture.reset();
        m_PreparedGroundTexture.reset();
        m_OccludersTexture.reset();
        m_VisibilityTexture.reset();
        m_AuxTexture.reset();
        m_Sampler.reset();
        m_GroundSampler.reset();
        m_SplatPipeline.reset();
        m_IntegratePipeline.reset();
        m_SplatShader.reset();
        m_IntegrateShader.reset();
        m_SplatDescriptorSetLayout.reset();
        m_IntegrateDescriptorSetLayout.reset();
        m_GroundHandle = {};
        m_UndergrowthInputHandle = {};
        m_EmptyUndergrowthHandle = {};
        m_UndergrowthHandle = {};
        m_WorldFieldHandle = {};
        m_OccludersHandle = {};
        m_VisibilityHandle = {};
        m_AuxHandle = {};
        m_Device = nullptr;
        m_LastParameters = {};
        m_LastUpdateSubmission = {};
        m_LastSkyOcclusionRevision = 0u;
        m_PreparedGroundLayout = {};
        m_LastGroundLayout = {};
        m_PreparedGroundLayoutRevision = 0u;
        m_PreparedGroundHeightsRevision = 0u;
        m_LastGroundLayoutRevision = 0u;
        m_LastGroundHeightsRevision = 0u;
        m_PreparedSkyWeight[0] = m_PreparedSkyWeight[1] = 0.0f;
        m_bPreparedFullSkyIntegration = false;
        m_LastSkyWeight[0] = m_LastSkyWeight[1] = 0.0f;
        m_bPreparedHasGround = false;
        m_bLastHasGround = false;
        m_bEmptyGroundInitialized = false;
        m_PreparedUndergrowth.reset();
        m_LastUndergrowth.reset();
        m_bEmptyUndergrowthInitialized = false;
        m_bHasAnchor = false;
        m_bHasValidData = false;
        m_bPrepared = false;
        m_bWarnedInvalidChunkRanges = false;
        m_bInitialized = false;
    }

    bool SkyOcclusionMapPass::EnsureTextures(const SkyOcclusionParameters& parameters)
    {
        const uint32_t arraySize = std::max(parameters.LevelCount, 2u);
        const uint32_t visibilityArraySize = std::max(2u * parameters.LevelCount, 2u);
        if (m_OccludersTexture && m_UndergrowthTexture && m_VisibilityTexture && m_AuxTexture &&
            m_OccludersTexture->GetWidth() == parameters.Resolution &&
            m_OccludersTexture->GetArraySize() == arraySize &&
            m_VisibilityTexture->GetArraySize() == visibilityArraySize)
        {
            return true;
        }
        // RHI の 2D 配列ビューには最低 2 層が必要で、未使用の層には書き込まない。
        RHI::TextureDesc desc;
        desc.Width = parameters.Resolution;
        desc.Height = parameters.Resolution;
        desc.ArraySize = arraySize;
        desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::ShaderWrite |
                     RHI::ResourceUsage::TransferSrc;
        desc.TextureFormat = RHI::Format::R32G32B32A32_FLOAT;
        desc.DebugName = "SkyOcclusion.Occluders";
        RHI::TexturePtr occluders = m_Device->CreateTexture(desc);
        desc.DebugName = "SkyOcclusion.Undergrowth";
        RHI::TexturePtr undergrowth = m_Device->CreateTexture(desc);
        desc.TextureFormat = RHI::Format::R16G16B16A16_FLOAT;
        // 可視率は前半に全種別、後半に樹冠だけの段を並べる。
        desc.ArraySize = visibilityArraySize;
        desc.DebugName = "SkyOcclusion.Visibility";
        RHI::TexturePtr visibility = m_Device->CreateTexture(desc);
        desc.ArraySize = arraySize;
        desc.DebugName = "SkyOcclusion.Aux";
        RHI::TexturePtr aux = m_Device->CreateTexture(desc);
        if (!occluders || !undergrowth || !visibility || !aux)
        {
            return false;
        }
        m_OccludersTexture = occluders;
        m_UndergrowthTexture = undergrowth;
        m_VisibilityTexture = visibility;
        m_AuxTexture = aux;
        m_bHasValidData = false;
        return true;
    }

    bool SkyOcclusionMapPass::PrepareUndergrowthUpload(FrameResourceLane* resources, bool bUploadAll)
    {
        const auto& layer = *m_PreparedUndergrowth;
        Container::VariableArray<size_t> changedTiles;
        uint64_t uploadBytes = 0u;
        for (size_t i = 0; i < layer.Tiles.size(); ++i)
        {
            const auto& tile = layer.Tiles[i];
            if (bUploadAll || tile.Revision != m_LastUndergrowth->Tiles[i].Revision)
            {
                changedTiles.push_back(i);
                uploadBytes += tile.Texels->size() * sizeof(SkyOcclusionUndergrowthTexel);
            }
        }
        if (changedTiles.empty())
        {
            return true;
        }
        if (!resources)
        {
            return false;
        }
        m_PreparedUndergrowthUpload = resources->AllocateUpload(uploadBytes, FrameUploadUsage::Vertex);
        if (!m_PreparedUndergrowthUpload.IsValid())
        {
            return false;
        }

        auto* destination = static_cast<uint8_t*>(m_PreparedUndergrowthUpload.CPUAddress);
        size_t offset = 0u;
        m_PreparedUndergrowthRegions.reserve(changedTiles.size());
        for (const size_t index : changedTiles)
        {
            const auto& texels = *layer.Tiles[index].Texels;
            const size_t bytes = texels.size() * sizeof(SkyOcclusionUndergrowthTexel);
            std::memcpy(destination + offset, texels.data(), bytes);
            const auto rect = GetSkyOcclusionUndergrowthTileRect(layer.Layout, index);
            RHI::TextureRegionCopy region;
            region.OffsetX = rect.BeginX;
            region.OffsetY = rect.BeginZ;
            region.Width = rect.Width;
            region.Height = rect.Height;
            region.BufferOffset = m_PreparedUndergrowthUpload.Offset + offset;
            m_PreparedUndergrowthRegions.push_back(region);
            offset += bytes;
        }
        return true;
    }

    bool SkyOcclusionMapPass::PrepareUpdate(const ViewRenderContext& context)
    {
        const SceneProxy& scene = *context.SnapshotScene;
        const SkyOcclusionParameters& parameters = scene.SkyOcclusion;
        if (!EnsureTextures(parameters))
        {
            return false;
        }
        float anchorX = m_AnchorX;
        float anchorZ = m_AnchorZ;
        if (parameters.bUseCenterOverride)
        {
            anchorX = parameters.CenterOverrideX;
            anchorZ = parameters.CenterOverrideZ;
        }
        else
        {
            const CameraProxy& camera = *context.MainCamera;
            const double distance = std::max(std::abs(static_cast<double>(camera.PositionX) - anchorX),
                                             std::abs(static_cast<double>(camera.PositionZ) - anchorZ));
            if (!m_bHasAnchor || distance > static_cast<double>(m_Settings.RecenterThresholdTexels) * parameters.BaseTexelMeters)
            {
                anchorX = camera.PositionX;
                anchorZ = camera.PositionZ;
            }
        }
        if (!IsAnchorRepresentable(parameters, anchorX, anchorZ))
        {
            NORVES_LOG_WARNING("SkyOcclusionMapPass", "追従位置をワールドテクセルで表せません");
            return false;
        }

        const RenderExtensionDataSet& extensions = scene.Extensions;
        Container::Span<const SkyOccluderChunkRange> chunkRanges =
            FindRenderExtensionArray(extensions, kSkyOcclusionChunkRangesKey);
        Container::Span<const SkyOccluderProxy> chunkOccluders =
            FindRenderExtensionArray(extensions, kSkyOcclusionChunkOccludersKey);
        if (!IsValidSkyOccluderChunkRanges(chunkRanges, chunkOccluders.size()))
        {
            if (!m_bWarnedInvalidChunkRanges)
            {
                NORVES_LOG_WARNING("SkyOcclusionMapPass", "チャンクの遮蔽物の範囲が不正なため、空として扱います");
                m_bWarnedInvalidChunkRanges = true;
            }
            chunkRanges = {};
            chunkOccluders = {};
        }
        const SkyOcclusionFieldLayout* groundLayout =
            FindRenderExtensionValue(extensions, kSkyOcclusionGroundLayoutKey);
        const Container::Span<const float> groundHeights =
            FindRenderExtensionArray(extensions, kSkyOcclusionGroundHeightsKey);
        const RenderExtensionBlob* layoutBlob = FindRenderExtensionBlob(
            extensions, kSkyOcclusionGroundLayoutKey.Name, ComputeRenderExtensionLayoutHash<SkyOcclusionFieldLayout>());
        const RenderExtensionBlob* heightsBlob = FindRenderExtensionBlob(
            extensions, kSkyOcclusionGroundHeightsKey.Name, ComputeRenderExtensionLayoutHash<float>());
        m_PreparedGroundLayoutRevision = layoutBlob ? layoutBlob->Revision : 0u;
        m_PreparedGroundHeightsRevision = heightsBlob ? heightsBlob->Revision : 0u;
        m_bPreparedHasGround = groundLayout && IsValidSkyOcclusionFieldLayout(*groundLayout) &&
            groundHeights.size() == static_cast<size_t>(groundLayout->Width) * groundLayout->Height;
        m_PreparedGroundLayout = m_bPreparedHasGround ? *groundLayout : SkyOcclusionFieldLayout{};
        const bool bGroundChanged = m_bPreparedHasGround != m_bLastHasGround ||
            m_PreparedGroundLayoutRevision != m_LastGroundLayoutRevision ||
            m_PreparedGroundHeightsRevision != m_LastGroundHeightsRevision ||
            !AreGroundLayoutsEqual(m_PreparedGroundLayout, m_LastGroundLayout);

        if (m_bPreparedHasGround && (bGroundChanged || !m_GroundTexture))
        {
            RHI::TextureDesc desc;
            desc.Width = groundLayout->Width;
            desc.Height = groundLayout->Height;
            desc.TextureFormat = RHI::Format::R32_FLOAT;
            desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
            desc.DebugName = "SkyOcclusion.GroundHeight";
            m_PreparedGroundTexture = m_Device->CreateTexture(desc);
            if (!m_PreparedGroundTexture || !context.FrameResources)
            {
                return false;
            }
            // コピーだけに使う切れ端は、ストレージ記述子の大きさの上限を受けない。
            m_PreparedGroundUpload = context.FrameResources->AllocateUploadData(
                groundHeights.data(), static_cast<uint64_t>(groundHeights.size()) * sizeof(float),
                FrameUploadUsage::Vertex);
            if (!m_PreparedGroundUpload.IsValid())
            {
                return false;
            }
        }
        else if (m_bPreparedHasGround)
        {
            m_PreparedGroundTexture = m_GroundTexture;
        }
        else
        {
            if (!m_EmptyGroundTexture)
            {
                RHI::TextureDesc desc;
                desc.TextureFormat = RHI::Format::R32_FLOAT;
                desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
                desc.DebugName = "SkyOcclusion.EmptyGroundHeight";
                m_EmptyGroundTexture = m_Device->CreateTexture(desc);
            }
            if (!m_EmptyGroundTexture)
            {
                return false;
            }
            m_PreparedGroundTexture = m_EmptyGroundTexture;
            if (!m_bEmptyGroundInitialized)
            {
                if (!context.FrameResources)
                {
                    return false;
                }
                const float emptyHeight = 0.0f;
                m_PreparedGroundUpload = context.FrameResources->AllocateUploadData(
                    &emptyHeight, sizeof(emptyHeight), FrameUploadUsage::Vertex);
                if (!m_PreparedGroundUpload.IsValid())
                {
                    return false;
                }
            }
        }

        m_PreparedUndergrowth = context.SnapshotGrassField ? context.SnapshotGrassField->Undergrowth : nullptr;
        if (m_PreparedUndergrowth && m_PreparedUndergrowth != m_LastUndergrowth &&
            !IsValidSkyOcclusionUndergrowthLayer(*m_PreparedUndergrowth))
        {
            m_PreparedUndergrowth.reset();
        }

        // 下草と世界の場の未接続時に共用する。RG32 の B 成分は常に 0 になる。
        if (!m_EmptyUndergrowthTexture)
        {
            RHI::TextureDesc desc;
            desc.TextureFormat = RHI::Format::R32G32_FLOAT;
            desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
            desc.DebugName = "SkyOcclusion.EmptyUndergrowth";
            m_EmptyUndergrowthTexture = m_Device->CreateTexture(desc);
        }
        if (!m_EmptyUndergrowthTexture)
        {
            return false;
        }
        if (!m_bEmptyUndergrowthInitialized)
        {
            if (!context.FrameResources)
            {
                return false;
            }
            const SkyOcclusionUndergrowthTexel empty{};
            m_PreparedEmptyUndergrowthUpload = context.FrameResources->AllocateUploadData(
                &empty, sizeof(empty), FrameUploadUsage::Vertex);
            if (!m_PreparedEmptyUndergrowthUpload.IsValid())
            {
                return false;
            }
        }
        bool bFullUndergrowth = false;
        if (m_PreparedUndergrowth)
        {
            const auto& layout = m_PreparedUndergrowth->Layout;
            // 転送に失敗した直後は比較する層が無い。寸法が合えば同じ画像を全面上書きできる。
            const bool bNewTexture = !m_UndergrowthInputTexture ||
                (m_LastUndergrowth ? !AreGroundLayoutsEqual(layout, m_LastUndergrowth->Layout)
                                   : m_UndergrowthInputTexture->GetWidth() != layout.Width ||
                                     m_UndergrowthInputTexture->GetHeight() != layout.Height);
            if (bNewTexture)
            {
                RHI::TextureDesc desc;
                desc.Width = layout.Width;
                desc.Height = layout.Height;
                desc.TextureFormat = RHI::Format::R32G32_FLOAT;
                desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
                desc.DebugName = "SkyOcclusion.UndergrowthInput";
                m_PreparedUndergrowthTexture = m_Device->CreateTexture(desc);
                if (!m_PreparedUndergrowthTexture)
                {
                    return false;
                }
            }
            else
            {
                m_PreparedUndergrowthTexture = m_UndergrowthInputTexture;
            }

            // 描画を飛ばした公開も含め、最後に記録した層との差だけで送信を決める。
            bFullUndergrowth = bNewTexture || !m_LastUndergrowth ||
                m_PreparedUndergrowth->FieldId != m_LastUndergrowth->FieldId;
            if ((bFullUndergrowth || m_PreparedUndergrowth != m_LastUndergrowth) &&
                !PrepareUndergrowthUpload(context.FrameResources, bFullUndergrowth))
            {
                return false;
            }
        }
        else
        {
            bFullUndergrowth = m_LastUndergrowth != nullptr;
            m_PreparedUndergrowthTexture = m_EmptyUndergrowthTexture;
        }

        m_PreparedParameters = parameters;
        m_PreparedAnchorX = anchorX;
        m_PreparedAnchorZ = anchorZ;
        m_PreparedRevision = scene.SkyOcclusionRevision;
        m_PreparedOccluders.clear();
        m_PreparedDynamicOccluders.clear();
        for (const SkyOccluderProxy& proxy : scene.SkyOccluders)
        {
            (IsSkyOccluderDynamic(proxy) ? m_PreparedDynamicOccluders : m_PreparedOccluders).push_back(proxy);
        }
        m_PreparedChunkRanges.clear();
        if (!chunkRanges.empty())
        {
            m_PreparedChunkRanges.assign(chunkRanges.begin(), chunkRanges.end());
        }
        SkyOcclusionMapGpuParams constants;
        constants.counts[0] = parameters.LevelCount;
        constants.counts[1] = parameters.Resolution;
        constants.heights[0] = parameters.GroundHeightMeters;
        constants.heights[1] = parameters.ReceiverHeightMeters;
        constants.heights[2] = parameters.MaxHorizonMeters;
        if (m_bPreparedHasGround)
        {
            ComputeSkyOcclusionFieldWorldToUv(m_PreparedGroundLayout, constants.groundUv);
            constants.inputs[0] = 1.0f;
        }
        if (m_PreparedUndergrowth)
        {
            ComputeSkyOcclusionFieldWorldToUv(m_PreparedUndergrowth->Layout, constants.undergrowthUv);
            constants.inputs[1] = 1.0f;
        }
        if (m_WorldFieldHandle.IsValid())
        {
            const WorldFieldState& field = context.PhysicalLighting.WorldField.Current;
            constants.worldField[0] = static_cast<float>(field.OriginXZ[0]);
            constants.worldField[1] = static_cast<float>(field.OriginXZ[1]);
            constants.worldField[2] = 1.0f / field.ExtentMeters;
            constants.inputs[2] = 1.0f;
        }
        ComputeSkyOcclusionSkyWeightCoefficients(scene.SkyAtmosphere.CloudCover,
            scene.SkyAtmosphere.OvercastZenithToHorizonRatio, m_PreparedSkyWeight[0], m_PreparedSkyWeight[1]);
        constants.skyWeight[0] = m_PreparedSkyWeight[0];
        constants.skyWeight[1] = m_PreparedSkyWeight[1];
        const bool bSkyWeightChanged = std::abs(m_PreparedSkyWeight[0] - m_LastSkyWeight[0]) > 0.01f ||
                                       std::abs(m_PreparedSkyWeight[1] - m_LastSkyWeight[1]) > 0.01f;
        TileGrid grids[SkyOcclusionMaxLevelCount];
        const bool bFull = !m_bHasValidData || NeedsFullRebuild(m_LastParameters, parameters) ||
            bGroundChanged || bFullUndergrowth;
        m_bPreparedFullSkyIntegration = bFull || bSkyWeightChanged;
        for (uint32_t level = 0u; level < SkyOcclusionMaxLevelCount; ++level)
        {
            m_PreparedWindowOrigin[level][0] = 0;
            m_PreparedWindowOrigin[level][1] = 0;
            m_PreparedTexelMeters[level] = 0.0f;
            if (level >= parameters.LevelCount)
            {
                continue;
            }
            int32_t& x = m_PreparedWindowOrigin[level][0];
            int32_t& z = m_PreparedWindowOrigin[level][1];
            ComputeSkyOcclusionWindowOrigin(parameters, level, anchorX, anchorZ, x, z);
            const float scale = GetSkyOcclusionLevelTexelMeters(parameters, level);
            m_PreparedTexelMeters[level] = scale;
            constants.windowOrigin[level][0] = x;
            constants.windowOrigin[level][1] = z;
            constants.texelMeters[level] = scale;
            grids[level] = MakeTileGrid(x, z, parameters.Resolution);
            if (bFull)
            {
                AddSplatRect(grids[level], grids[level].Window);
                MarkTiles(grids[level], grids[level].Window, grids[level].Integrate);
                continue;
            }
            if (bSkyWeightChanged)
            {
                MarkTiles(grids[level], grids[level].Window, grids[level].Integrate);
            }
            const Rect previous = {m_WindowOrigin[level][0], m_WindowOrigin[level][1],
                                   static_cast<int64_t>(m_WindowOrigin[level][0]) + parameters.Resolution,
                                   static_cast<int64_t>(m_WindowOrigin[level][1]) + parameters.Resolution};
            AddExposedWindow(grids[level], previous);
            if (m_LastSkyOcclusionRevision != scene.SkyOcclusionRevision)
            {
                AddChangedOccluders(grids[level], scale, m_LastOccluders, m_PreparedOccluders);
            }
            AddChangedChunkRanges(grids[level], scale, m_LastChunkRanges, chunkRanges);
            AddWindowBands(grids[level], previous, scale, GetSkyOcclusionOwnLevelReach(parameters, level),
                           level + 1u == parameters.LevelCount, parameters.MaxHorizonMeters);
        }
        if (!bFull)
        {
            size_t undergrowthRectBegin[SkyOcclusionMaxLevelCount] = {};
            for (uint32_t level = 0u; level < parameters.LevelCount; ++level)
            {
                undergrowthRectBegin[level] = grids[level].SplatRects.size();
            }
            if (!m_PreparedUndergrowthRegions.empty())
            {
                AddUndergrowthRects(grids, m_PreparedTexelMeters, parameters.LevelCount,
                                     m_PreparedUndergrowth->Layout, m_PreparedUndergrowthRegions);
            }
            for (const SkyOccluderProxy& proxy : m_LastDynamicOccluders)
            {
                AddOccluderRect(grids[0], proxy, m_PreparedTexelMeters[0], true);
            }
            for (const SkyOccluderProxy& proxy : m_PreparedDynamicOccluders)
            {
                AddOccluderRect(grids[0], proxy, m_PreparedTexelMeters[0], true);
            }
            if (constants.inputs[2] > 0.5f)
            {
                AddFlattenInteractorRects(grids[0], m_PreparedTexelMeters[0], context.SnapshotWorldFieldInteractors);
            }
            AddIntegrationFromSplat(grids, m_PreparedTexelMeters, parameters.LevelCount, parameters.MaxHorizonMeters,
                                    undergrowthRectBegin);
            if (!grids[0].FineSplatRects.empty())
            {
                // 段が一つなら最も粗い段として到達距離の先も水平線の上限まで標本される。
                const float reachMeters = parameters.LevelCount <= 1u ? parameters.MaxHorizonMeters :
                    std::min(GetSkyOcclusionOwnLevelReach(parameters, 0u), parameters.MaxHorizonMeters);
                AddFineIntegrationFromSplat(grids[0], m_PreparedTexelMeters[0], reachMeters);
            }
        }

        Container::VariableArray<SkyOcclusionWorkTile> splatTiles;
        Container::VariableArray<SkyOcclusionWorkTile> integrateTiles;
        for (uint32_t level = 0u; level < parameters.LevelCount; ++level)
        {
            CollectTiles(grids[level], level, grids[level].Splat, splatTiles);
            CollectTiles(grids[level], level, grids[level].Integrate, integrateTiles);
        }
        if (splatTiles.empty() && integrateTiles.empty())
        {
            return true;
        }
        if (!context.FrameResources)
        {
            return false;
        }

        FrameResourceLane& lane = *context.FrameResources;
        FrameUploadAllocation proxiesAllocation;
        FrameUploadAllocation indicesAllocation;
        if (!splatTiles.empty())
        {
            Container::VariableArray<SkyOccluderProxy> input = scene.SkyOccluders;
            for (const SkyOccluderChunkRange& range : chunkRanges)
            {
                const Container::Span<const SkyOccluderProxy> chunk = chunkOccluders.subspan(range.Offset, range.Count);
                input.insert(input.end(), chunk.begin(), chunk.end());
            }
            Container::VariableArray<SkyOccluderProxy> packed;
            Container::VariableArray<uint32_t> indices;
            const uint64_t deviceLimit = m_Device->GetCapabilities().MaxStorageBufferRange;
            const uint64_t storageLimit = deviceLimit == 0u ? UINT32_MAX : std::min<uint64_t>(deviceLimit, UINT32_MAX);
            if (!BuildBins(splatTiles, input, m_PreparedTexelMeters, packed, indices, storageLimit))
            {
                NORVES_LOG_WARNING("SkyOcclusionMapPass", "遮蔽物の一覧がストレージバッファの上限を超えました");
                return false;
            }
            // 遮蔽物が 0 個でも未参照のストレージ記述子には領域が必要。
            const SkyOccluderProxy emptyProxy{};
            proxiesAllocation = lane.AllocateUploadData(packed.empty() ? &emptyProxy : packed.data(),
                packed.empty() ? sizeof(emptyProxy) : static_cast<uint64_t>(packed.size()) * sizeof(SkyOccluderProxy),
                FrameUploadUsage::Storage);
            indicesAllocation = lane.AllocateUploadData(indices.data(),
                static_cast<uint64_t>(indices.size()) * sizeof(uint32_t), FrameUploadUsage::Storage);
            if (!proxiesAllocation.IsValid() || !indicesAllocation.IsValid())
            {
                return false;
            }
        }

        const auto prepareDispatches = [&](const Container::VariableArray<SkyOcclusionWorkTile>& tiles,
                                           bool bSplat, Container::VariableArray<PreparedDispatch>& dispatches)
        {
            for (size_t offset = 0u; offset < tiles.size(); offset += kMaxDispatchTiles)
            {
                const uint32_t count = static_cast<uint32_t>(std::min<size_t>(kMaxDispatchTiles, tiles.size() - offset));
                constants.counts[2] = count;
                const FrameUploadAllocation uniform = lane.AllocateConstants(constants);
                const FrameUploadAllocation work = lane.AllocateUploadData(tiles.data() + offset,
                    static_cast<uint64_t>(count) * sizeof(SkyOcclusionWorkTile), FrameUploadUsage::Storage);
                const FrameDescriptorAllocation descriptor = lane.AllocateDescriptorSet(
                    bSplat ? m_SplatDescriptorSetLayout : m_IntegrateDescriptorSetLayout);
                if (!uniform.IsValid() || !work.IsValid() || !descriptor.IsValid())
                {
                    return false;
                }
                const RHI::DescriptorSetPtr& set = descriptor.Set;
                set->BindConstantBuffer(0u, uniform.Buffer, uniform.GetOffset32(), uniform.GetSize32());
                if (bSplat)
                {
                    BindStorage(set, 1u, proxiesAllocation);
                    BindStorage(set, 2u, work);
                    BindStorage(set, 3u, indicesAllocation);
                    set->BindStorageTexture(4u, m_OccludersTexture);
                    set->BindTexture(5u, m_PreparedGroundTexture);
                    set->BindSampler(5u, m_GroundSampler);
                    set->BindTexture(6u, m_PreparedUndergrowthTexture);
                    set->BindSampler(6u, m_GroundSampler);
                    // 実際の世界の場はグラフの資源が揃う Execute で結び直す。
                    set->BindTexture(7u, m_EmptyUndergrowthTexture);
                    set->BindSampler(7u, m_GroundSampler);
                    set->BindStorageTexture(8u, m_UndergrowthTexture);
                }
                else
                {
                    BindStorage(set, 1u, work);
                    set->BindStorageTexture(2u, m_OccludersTexture);
                    set->BindStorageTexture(3u, m_VisibilityTexture);
                    set->BindStorageTexture(4u, m_AuxTexture);
                    set->BindStorageTexture(5u, m_UndergrowthTexture);
                }
                set->Update();
                dispatches.push_back({set, count});
            }
            return true;
        };
        return prepareDispatches(splatTiles, true, m_SplatDispatches) &&
               prepareDispatches(integrateTiles, false, m_IntegrateDispatches);
    }

    void SkyOcclusionMapPass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void SkyOcclusionMapPass::Execute(ViewRenderContext& /*context*/)
    {
        // 記録と公開はレンダーグラフ経由で行う。
    }

    void SkyOcclusionMapPass::Declare(RenderGraphBuilder& builder)
    {
        m_bPrepared = false;
        m_SplatDispatches.clear();
        m_IntegrateDispatches.clear();
        m_PreparedGroundUpload = {};
        m_PreparedUndergrowthRegions.clear();
        m_PreparedUndergrowthUpload = {};
        m_PreparedEmptyUndergrowthUpload = {};
        m_PreparedGroundTexture.reset();
        m_PreparedUndergrowthTexture.reset();
        m_PreparedUndergrowth.reset();
        m_GroundHandle = {};
        m_UndergrowthInputHandle = {};
        m_EmptyUndergrowthHandle = {};
        m_UndergrowthHandle = {};
        m_WorldFieldHandle = {};
        m_OccludersHandle = {};
        m_VisibilityHandle = {};
        m_AuxHandle = {};
        const ViewRenderContext* context = builder.GetContext();
        if (!m_bInitialized || !m_bEnabled || !context || !context->CommandList || !context->SnapshotScene ||
            !context->SnapshotScene->SkyOcclusion.bEnabled ||
            (!context->SnapshotScene->SkyOcclusion.bUseCenterOverride && !context->MainCamera))
        {
            return;
        }
        if (m_LastUpdateSubmission.IsSet())
        {
            const FrameSubmissionOutcome outcome = context->FrameResources
                ? context->FrameResources->GetSubmissionOutcome(m_LastUpdateSubmission)
                : FrameSubmissionOutcome::Unknown;
            if (outcome == FrameSubmissionOutcome::Aborted || outcome == FrameSubmissionOutcome::Unknown)
            {
                // 提出されなかった記録は layout も実行されていないため、画像ごと作り直す。
                m_OccludersTexture.reset();
                m_UndergrowthTexture.reset();
                m_UndergrowthInputTexture.reset();
                m_LastUndergrowth.reset();
                m_EmptyUndergrowthTexture.reset();
                m_bEmptyUndergrowthInitialized = false;
                m_VisibilityTexture.reset();
                m_AuxTexture.reset();
                m_GroundTexture.reset();
                m_EmptyGroundTexture.reset();
                m_bEmptyGroundInitialized = false;
                m_bHasValidData = false;
                m_bHasAnchor = false;
            }
            if (outcome != FrameSubmissionOutcome::Recording)
            {
                m_LastUpdateSubmission = {};
            }
        }
        const WorldFieldState& field = context->PhysicalLighting.WorldField.Current;
        if (field.bValid && std::isfinite(field.OriginXZ[0]) && std::isfinite(field.OriginXZ[1]) &&
            std::isfinite(field.ExtentMeters) && field.ExtentMeters > 0.0f &&
            std::isfinite(static_cast<float>(field.OriginXZ[0])) &&
            std::isfinite(static_cast<float>(field.OriginXZ[1])) && std::isfinite(1.0f / field.ExtentMeters))
        {
            builder.TryGetTexture(RenderGraphResourceNames::WorldFieldCurrent, m_WorldFieldHandle);
        }
        try
        {
            m_bPrepared = PrepareUpdate(*context);
        }
        catch (const std::exception&)
        {
            m_bPrepared = false;
        }
        if (!m_bPrepared)
        {
            NORVES_LOG_WARNING("SkyOcclusionMapPass", "空の遮蔽マップの更新を準備できませんでした");
            return;
        }
        m_GroundHandle = builder.ImportTexture(m_PreparedGroundTexture,
            GetTextureState(*context, m_PreparedGroundTexture), "SkyOcclusion.GroundHeight");
        m_EmptyUndergrowthHandle = builder.ImportTexture(m_EmptyUndergrowthTexture,
            GetTextureState(*context, m_EmptyUndergrowthTexture), "SkyOcclusion.EmptyUndergrowth");
        m_UndergrowthInputHandle = m_PreparedUndergrowth
            ? builder.ImportTexture(m_PreparedUndergrowthTexture,
                GetTextureState(*context, m_PreparedUndergrowthTexture), "SkyOcclusion.UndergrowthInput")
            : m_EmptyUndergrowthHandle;
        m_UndergrowthHandle = builder.ImportTexture(m_UndergrowthTexture,
            GetTextureState(*context, m_UndergrowthTexture), "SkyOcclusion.Undergrowth");
        const RGResourceHandle occluders = builder.ImportTexture(m_OccludersTexture,
            GetTextureState(*context, m_OccludersTexture), "SkyOcclusion.Occluders");
        const RGResourceHandle visibility = builder.ImportTexture(m_VisibilityTexture,
            GetTextureState(*context, m_VisibilityTexture), "SkyOcclusion.Visibility");
        const RGResourceHandle aux = builder.ImportTexture(m_AuxTexture,
            GetTextureState(*context, m_AuxTexture), "SkyOcclusion.Aux");
        if (!m_GroundHandle.IsValid() || !m_EmptyUndergrowthHandle.IsValid() ||
            !m_UndergrowthInputHandle.IsValid() || !m_UndergrowthHandle.IsValid() ||
            !occluders.IsValid() || !visibility.IsValid() || !aux.IsValid() ||
            !builder.PublishTexture(RenderGraphResourceNames::SkyOcclusionOccluders, occluders) ||
            !builder.PublishTexture(RenderGraphResourceNames::SkyOcclusionVisibility, visibility) ||
            !builder.PublishTexture(RenderGraphResourceNames::SkyOcclusionAux, aux) ||
            !builder.TryGetTexture(RenderGraphResourceNames::SkyOcclusionOccluders, m_OccludersHandle) ||
            !builder.TryGetTexture(RenderGraphResourceNames::SkyOcclusionVisibility, m_VisibilityHandle) ||
            !builder.TryGetTexture(RenderGraphResourceNames::SkyOcclusionAux, m_AuxHandle))
        {
            m_bPrepared = false;
            return;
        }
        if (m_WorldFieldHandle.IsValid())
        {
            builder.Read(m_WorldFieldHandle.ToResourceHandle(), RHI::ResourceState::ShaderResource);
        }
        if (m_PreparedEmptyUndergrowthUpload.IsValid())
        {
            builder.Write(m_EmptyUndergrowthHandle, RHI::ResourceState::CopyDest, RHI::ResourceState::ShaderResource);
        }
        else
        {
            builder.Read(m_EmptyUndergrowthHandle, RHI::ResourceState::ShaderResource);
        }
        if (m_PreparedUndergrowth)
        {
            if (m_PreparedUndergrowthUpload.IsValid())
            {
                builder.Write(m_UndergrowthInputHandle, RHI::ResourceState::CopyDest, RHI::ResourceState::ShaderResource);
            }
            else
            {
                builder.Read(m_UndergrowthInputHandle, RHI::ResourceState::ShaderResource);
            }
        }
        if (m_PreparedGroundUpload.IsValid())
        {
            builder.Write(m_GroundHandle, RHI::ResourceState::CopyDest, RHI::ResourceState::ShaderResource);
        }
        else
        {
            builder.Read(m_GroundHandle, RHI::ResourceState::ShaderResource);
        }
        if (!m_SplatDispatches.empty() || !m_IntegrateDispatches.empty())
        {
            builder.Write(occluders, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::ShaderResource);
            builder.Write(m_UndergrowthHandle, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::ShaderResource);
            builder.Write(visibility, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::ShaderResource);
            builder.Write(aux, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::ShaderResource);
        }
        else
        {
            builder.Read(occluders, RHI::ResourceState::ShaderResource);
            builder.Read(m_UndergrowthHandle, RHI::ResourceState::ShaderResource);
            builder.Read(visibility, RHI::ResourceState::ShaderResource);
            builder.Read(aux, RHI::ResourceState::ShaderResource);
        }
        builder.PreserveInsertionOrder();
    }

    void SkyOcclusionMapPass::PublishContextResources(RenderGraphResources& resources, ViewRenderContext& context) const
    {
        if (!m_bPrepared || !m_OccludersHandle.IsValid() || !m_VisibilityHandle.IsValid() || !m_AuxHandle.IsValid() ||
            !resources.GetTexture(m_OccludersHandle) || !resources.GetTexture(m_VisibilityHandle) ||
            !resources.GetTexture(m_AuxHandle))
        {
            return;
        }
        context.SkyOcclusion.Publish(m_PreparedParameters, m_VisibilityTexture, m_AuxTexture, m_Sampler,
                                     m_PreparedWindowOrigin, m_PreparedTexelMeters,
                                     m_PreparedParameters.LevelCount, m_PreparedParameters.Resolution, true);
    }

    void SkyOcclusionMapPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_bPrepared || !context.CommandList || !resources.GetTexture(m_GroundHandle) ||
            !resources.GetTexture(m_OccludersHandle) || !resources.GetTexture(m_VisibilityHandle) ||
            !resources.GetTexture(m_AuxHandle) || !resources.GetTexture(m_UndergrowthHandle) ||
            !resources.GetTexture(m_UndergrowthInputHandle) || !resources.GetTexture(m_EmptyUndergrowthHandle) ||
            ((m_PreparedGroundUpload.IsValid() || m_PreparedUndergrowthUpload.IsValid() ||
              m_PreparedEmptyUndergrowthUpload.IsValid() || !m_SplatDispatches.empty() || !m_IntegrateDispatches.empty()) &&
             !context.FrameResources))
        {
            return;
        }
        RHI::ICommandList& commands = *context.CommandList;
        const bool bGroundUpload = m_PreparedGroundUpload.IsValid();
        const bool bUndergrowthUpload = m_PreparedUndergrowthUpload.IsValid();
        const bool bEmptyUndergrowthUpload = m_PreparedEmptyUndergrowthUpload.IsValid();
        const bool bDispatch = !m_SplatDispatches.empty() || !m_IntegrateDispatches.empty();
        const RHI::TexturePtr worldField = bDispatch && m_WorldFieldHandle.IsValid()
            ? resources.GetTexture(m_WorldFieldHandle) : m_EmptyUndergrowthTexture;
        if (!worldField)
        {
            return;
        }
        if (bEmptyUndergrowthUpload)
        {
            commands.CopyBufferToTexture(m_PreparedEmptyUndergrowthUpload.Buffer, m_EmptyUndergrowthTexture,
                m_EmptyUndergrowthTexture->GetWidth(), m_EmptyUndergrowthTexture->GetHeight(),
                m_PreparedEmptyUndergrowthUpload.Offset);
            commands.TextureBarrier(m_EmptyUndergrowthTexture, RHI::ResourceState::CopyDest,
                                    RHI::ResourceState::ShaderResource);
        }
        bool bUndergrowthCopied = true;
        if (bUndergrowthUpload)
        {
            for (const auto& region : m_PreparedUndergrowthRegions)
            {
                if (!commands.CopyBufferToTextureRegion(m_PreparedUndergrowthUpload.Buffer,
                                                        m_PreparedUndergrowthTexture, region))
                {
                    bUndergrowthCopied = false;
                }
            }
            commands.TextureBarrier(m_PreparedUndergrowthTexture, RHI::ResourceState::CopyDest,
                                    RHI::ResourceState::ShaderResource);
        }
        if (bGroundUpload)
        {
            // グラフが CopyDest へ移した後、写し込みより先に高さを転送して読み取り状態へ戻す。
            commands.CopyBufferToTexture(m_PreparedGroundUpload.Buffer, m_PreparedGroundTexture,
                m_PreparedGroundTexture->GetWidth(), m_PreparedGroundTexture->GetHeight(),
                m_PreparedGroundUpload.Offset);
            commands.TextureBarrier(m_PreparedGroundTexture, RHI::ResourceState::CopyDest,
                                    RHI::ResourceState::ShaderResource);
        }
        if (bDispatch)
        {
            commands.SetPipeline(m_SplatPipeline);
            for (const PreparedDispatch& dispatch : m_SplatDispatches)
            {
                // このフレームの専用記述子だけを変更し、他パスの並列記録と共有しない。
                dispatch.DescriptorSet->BindTexture(7u, worldField);
                dispatch.DescriptorSet->Update();
                commands.SetDescriptorSet(dispatch.DescriptorSet, 0u);
                commands.Dispatch(dispatch.TileCount, 1u, 1u);
            }
            if (!m_SplatDispatches.empty())
            {
                commands.TextureBarrier(m_OccludersTexture, RHI::ResourceState::UnorderedAccess,
                                        RHI::ResourceState::UnorderedAccess);
                commands.TextureBarrier(m_UndergrowthTexture, RHI::ResourceState::UnorderedAccess,
                                        RHI::ResourceState::UnorderedAccess);
            }
            commands.SetPipeline(m_IntegratePipeline);
            for (const PreparedDispatch& dispatch : m_IntegrateDispatches)
            {
                commands.SetDescriptorSet(dispatch.DescriptorSet, 0u);
                commands.Dispatch(dispatch.TileCount, 1u, 1u);
            }
            commands.TextureBarrier(m_OccludersTexture, RHI::ResourceState::UnorderedAccess,
                                    RHI::ResourceState::ShaderResource);
            commands.TextureBarrier(m_UndergrowthTexture, RHI::ResourceState::UnorderedAccess,
                                    RHI::ResourceState::ShaderResource);
            commands.TextureBarrier(m_VisibilityTexture, RHI::ResourceState::UnorderedAccess,
                                    RHI::ResourceState::ShaderResource);
            commands.TextureBarrier(m_AuxTexture, RHI::ResourceState::UnorderedAccess,
                                    RHI::ResourceState::ShaderResource);
        }
        if (bGroundUpload || bUndergrowthUpload || bEmptyUndergrowthUpload || bDispatch)
        {
            // 借りる口が提出の成否を保持し、中止された更新の再利用を防ぐ。
            m_LastUpdateSubmission = context.FrameResources->GetGeneration();
        }
        if (m_bPreparedHasGround)
        {
            m_GroundTexture = m_PreparedGroundTexture;
        }
        else
        {
            m_GroundTexture.reset();
            if (bGroundUpload)
            {
                m_bEmptyGroundInitialized = true;
            }
        }
        m_UndergrowthInputTexture = m_PreparedUndergrowth ? m_PreparedUndergrowthTexture : RHI::TexturePtr{};
        if (bEmptyUndergrowthUpload)
        {
            m_bEmptyUndergrowthInitialized = true;
        }
        m_PreparedGroundUpload = {};
        m_PreparedUndergrowthRegions.clear();
        m_PreparedUndergrowthUpload = {};
        m_PreparedEmptyUndergrowthUpload = {};
        m_AnchorX = m_PreparedAnchorX;
        m_AnchorZ = m_PreparedAnchorZ;
        for (uint32_t level = 0u; level < SkyOcclusionMaxLevelCount; ++level)
        {
            m_WindowOrigin[level][0] = m_PreparedWindowOrigin[level][0];
            m_WindowOrigin[level][1] = m_PreparedWindowOrigin[level][1];
        }
        m_LastParameters = m_PreparedParameters;
        m_LastSkyOcclusionRevision = m_PreparedRevision;
        m_LastGroundLayout = m_PreparedGroundLayout;
        m_LastGroundLayoutRevision = m_PreparedGroundLayoutRevision;
        m_LastGroundHeightsRevision = m_PreparedGroundHeightsRevision;
        m_LastUndergrowth = bUndergrowthCopied ? m_PreparedUndergrowth : nullptr;
        if (m_bPreparedFullSkyIntegration)
        {
            // 全段の積分時だけ更新し、小さな係数変化を次の全段更新まで蓄える。
            m_LastSkyWeight[0] = m_PreparedSkyWeight[0];
            m_LastSkyWeight[1] = m_PreparedSkyWeight[1];
        }
        m_bLastHasGround = m_bPreparedHasGround;
        m_LastOccluders = std::move(m_PreparedOccluders);
        m_LastDynamicOccluders = std::move(m_PreparedDynamicOccluders);
        m_LastChunkRanges = std::move(m_PreparedChunkRanges);
        m_bHasAnchor = true;
        // コピーに失敗したら、次のフレームで下草が無くなっても全段を作り直す。
        m_bHasValidData = bUndergrowthCopied;
        PublishContextResources(resources, context);
    }

    bool SkyOcclusionMapPass::DeclaresAllLayoutChanges() const
    {
        return true;
    }

    RGRecordPolicy SkyOcclusionMapPass::GetRecordPolicy() const
    {
        return RGRecordPolicy::Parallel;
    }

    void SkyOcclusionMapPass::PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context)
    {
        PublishContextResources(resources, context);
    }
} // namespace NorvesLib::Core::Rendering
