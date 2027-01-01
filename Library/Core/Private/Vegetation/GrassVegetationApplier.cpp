#include "Vegetation/GrassVegetationApplier.h"

#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        uint64_t ChunkKey(GrassChunkCoord coord)
        {
            return (static_cast<uint64_t>(static_cast<uint32_t>(coord.X)) << 32) | static_cast<uint32_t>(coord.Z);
        }

        bool ValidLayer(float size, uint32_t resolution)
        {
            return resolution > 0 && static_cast<uint64_t>(resolution) * resolution <= UINT32_MAX / 4 &&
                   size / static_cast<float>(resolution) > 0.0f;
        }

        struct AxisRange
        {
            int64_t Begin;
            int64_t End;

            bool Contains(int32_t index) const
            {
                return Begin <= index && index < End;
            }
        };

        // 右端を含めない。最大座標の次まで表せるよう、範囲を絞ってから 64 ビット整数にする。
        AxisRange Overlap(int32_t index, double size, double otherSize)
        {
            constexpr double first = INT32_MIN;
            constexpr double end = static_cast<double>(INT32_MAX) + 1;
            const double lower = std::floor(index * size / otherSize);
            const double upper = std::ceil((index + 1.0) * size / otherSize);
            return {static_cast<int64_t>(std::clamp(lower, first, end)),
                    static_cast<int64_t>(std::clamp(upper, first, end))};
        }

        float PixelCenter(int32_t chunk, uint32_t pixel, const GrassFieldDesc& desc)
        {
            const double size = desc.ChunkSizeMeters;
            return static_cast<float>(chunk * size + (pixel + 0.5) * (size / desc.LayerAResolution));
        }

        double PixelChunk(int32_t axis, uint32_t pixel, const GrassFieldDesc& desc, double size)
        {
            return std::floor(PixelCenter(axis, pixel, desc) / size);
        }

        AxisRange GrassRange(int32_t axis, double size, const GrassFieldDesc& desc)
        {
            AxisRange range = Overlap(axis, size, desc.ChunkSizeMeters);
            // 遠方では範囲の外の画素中心も float に丸めるとこのチャンクに入る。
            while (range.Begin > INT32_MIN &&
                   PixelChunk(static_cast<int32_t>(range.Begin - 1), desc.LayerAResolution - 1, desc, size) == axis)
            {
                --range.Begin;
            }
            while (range.End <= INT32_MAX && PixelChunk(static_cast<int32_t>(range.End), 0, desc, size) == axis)
            {
                ++range.End;
            }
            return range;
        }

        AxisRange VegetationRange(int32_t axis, const GrassFieldDesc& desc, double size)
        {
            AxisRange range = Overlap(axis, desc.ChunkSizeMeters, size);
            const double first = PixelChunk(axis, 0, desc, size);
            const double last = PixelChunk(axis, desc.LayerAResolution - 1, desc, size);
            if (first >= INT32_MIN && first < static_cast<double>(range.Begin))
            {
                range.Begin = static_cast<int64_t>(first);
            }
            if (last <= INT32_MAX && last >= static_cast<double>(range.End))
            {
                range.End = static_cast<int64_t>(last) + 1;
            }
            return range;
        }

        bool IsUniformOne(GrassChunkCoord coord, const GrassFieldDesc& desc, const VegetationState& state)
        {
            const double size = state.GetConfig().ChunkSizeMeters;
            const AxisRange xs = VegetationRange(coord.X, desc, size);
            const AxisRange zs = VegetationRange(coord.Z, desc, size);
            const auto uniform = [&state](int32_t x, int32_t z)
            {
                float ratio;
                return state.TryGetUniformRatio({x, z}, VegetationKind::Grass, ratio) && ratio == 1.0f;
            };

            // 植生のチャンクが画素より細かいときは、画素中心のない区間を飛ばす。
            if (xs.End - xs.Begin > desc.LayerAResolution + 1 || zs.End - zs.Begin > desc.LayerAResolution + 1)
            {
                for (uint32_t j = 0; j < desc.LayerAResolution; ++j)
                {
                    const double z = PixelChunk(coord.Z, j, desc, size);
                    if (z < INT32_MIN || z > INT32_MAX)
                    {
                        continue;
                    }
                    for (uint32_t i = 0; i < desc.LayerAResolution; ++i)
                    {
                        const double x = PixelChunk(coord.X, i, desc, size);
                        if (x >= INT32_MIN && x <= INT32_MAX && !uniform(static_cast<int32_t>(x), static_cast<int32_t>(z)))
                        {
                            return false;
                        }
                    }
                }
                return true;
            }
            for (int64_t z = zs.Begin; z < zs.End; ++z)
            {
                for (int64_t x = xs.Begin; x < xs.End; ++x)
                {
                    if (!uniform(static_cast<int32_t>(x), static_cast<int32_t>(z)))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        struct CellRun
        {
            uint32_t Begin;
            uint32_t End;
            float Position;
        };

        void BuildRuns(int32_t axis, const GrassFieldDesc& desc, const VegetationStateConfig& config,
                       Container::VariableArray<CellRun>& runs)
        {
            runs.clear();
            const double size = config.ChunkSizeMeters;
            const double lastCell = size / config.CellSizeMeters - 1;
            double previousChunk = 0;
            double previousCell = 0;
            for (uint32_t i = 0; i < desc.LayerAResolution; ++i)
            {
                // 境目で GetRatio と一致させるため、渡す座標を先に float に丸める。
                const float position = PixelCenter(axis, i, desc);
                const double chunk = std::floor(position / size);
                const double cell = std::clamp(std::floor((position - chunk * size) / config.CellSizeMeters), 0.0, lastCell);
                if (runs.empty() || chunk != previousChunk || cell != previousCell)
                {
                    runs.push_back({i, i + 1, position});
                    previousChunk = chunk;
                    previousCell = cell;
                }
                else
                {
                    runs.back().End = i + 1;
                }
            }
        }

        struct PixelWorkspace
        {
            Container::VariableArray<CellRun> Rows;
            Container::VariableArray<CellRun> Columns;
            Container::VariableArray<Container::VariableArray<uint8_t>> Layers;

            bool Scale(GrassChunkUpdate& update, const GrassFieldDesc& desc, const VegetationState& state)
            {
                BuildRuns(update.Coord.X, desc, state.GetConfig(), Columns);
                BuildRuns(update.Coord.Z, desc, state.GetConfig(), Rows);
                auto& pixels = Layers.emplace_back(update.LayerA.begin(), update.LayerA.end());
                bool bHasGrass = false;
                for (const CellRun& row : Rows)
                {
                    for (const CellRun& column : Columns)
                    {
                        // 割合 0 の升目に隣の草が混ざらないよう、升目の間は補間しない。
                        const float ratio = state.GetRatio(column.Position, row.Position, VegetationKind::Grass);
                        for (uint32_t z = row.Begin; z < row.End; ++z)
                        {
                            uint8_t* p = pixels.data() + (z * desc.LayerAResolution + column.Begin) * 4;
                            for (uint32_t x = column.Begin; x < column.End; ++x, p += 4)
                            {
                                p[0] = static_cast<uint8_t>(std::round(p[0] * ratio));
                                p[1] = static_cast<uint8_t>(std::round(p[1] * ratio));
                                bHasGrass = bHasGrass || p[0] != 0;
                            }
                        }
                    }
                }
                const bool bModified = std::memcmp(pixels.data(), update.LayerA.data(), pixels.size()) != 0;
                update.LayerA = pixels;
                update.bRemove = !bHasGrass;
                return bModified;
            }
        };

        bool Differs(const GrassField& field, const GrassChunkUpdate& update)
        {
            Container::Span<const uint8_t> layerA;
            Container::Span<const uint8_t> layerB;
            if (!field.GetChunkPixels(update.Coord, layerA, layerB))
            {
                return !update.bRemove;
            }
            return update.bRemove || layerA.size() != update.LayerA.size() || layerB.size() != update.LayerB.size() ||
                   std::memcmp(layerA.data(), update.LayerA.data(), layerA.size()) != 0 ||
                   std::memcmp(layerB.data(), update.LayerB.data(), layerB.size()) != 0;
        }

        bool IsHidden(GrassChunkCoord coord, double size, const GrassVegetationView& view)
        {
            bool bOutside = false;
            for (const auto& plane : view.Frustum.Planes)
            {
                if (!std::isfinite(plane.x) || !std::isfinite(plane.y) ||
                    !std::isfinite(plane.z) || !std::isfinite(plane.w))
                {
                    return false;
                }
                // 平面の内側に最も近い頂点でも負なら、箱全体が外側にある。
                const double x = (coord.X + (plane.x >= 0 ? 1.0 : 0.0)) * size;
                const double y = plane.y >= 0 ? view.MaxY : view.MinY;
                const double z = (coord.Z + (plane.z >= 0 ? 1.0 : 0.0)) * size;
                if (plane.x * x + plane.y * y + plane.z * z + plane.w < 0)
                {
                    bOutside = true;
                }
            }
            return bOutside;
        }
    } // namespace

    GrassVegetationApplier::GrassVegetationApplier(GrassField& field, const VegetationState& state)
        : m_Field(field)
        , m_State(state)
    {
        Container::VariableArray<VegetationChunkCoord> changes;
        m_State.CollectChanges(VegetationKind::Grass, m_Cursor, changes);
    }

    bool GrassVegetationApplier::SetBakedChunks(Container::Span<const GrassChunkUpdate> updates)
    {
        const auto& desc = m_Field.GetDesc();
        if ((!updates.empty() && !updates.data()) || !std::isfinite(desc.ChunkSizeMeters) ||
            !ValidLayer(desc.ChunkSizeMeters, desc.LayerAResolution) ||
            !ValidLayer(desc.ChunkSizeMeters, desc.LayerBResolution))
        {
            return false;
        }
        const uint32_t bytesA = desc.LayerAResolution * desc.LayerAResolution * 4;
        const uint32_t bytesB = desc.LayerBResolution * desc.LayerBResolution * 4;
        Container::UnorderedMap<uint64_t, GrassChunkUpdate> last;
        for (const auto& update : updates)
        {
            bool bHasGrass = false;
            if (!update.bRemove)
            {
                if (!update.LayerA.data() || !update.LayerB.data() ||
                    update.LayerA.size() != bytesA || update.LayerB.size() != bytesB)
                {
                    return false;
                }
                for (size_t i = 0; i < bytesA; i += 4)
                {
                    if (update.LayerA[i + 3] >= GrassSpeciesMaxCount)
                    {
                        return false;
                    }
                    bHasGrass = bHasGrass || update.LayerA[i] != 0;
                }
            }
            auto& entry = last[ChunkKey(update.Coord)];
            entry = update;
            entry.bRemove = !bHasGrass;
        }

        size_t count = m_Baked.size();
        for (const auto& [key, update] : last)
        {
            count -= m_Baked.contains(key);
            count += !update.bRemove;
        }
        if (count > UINT32_MAX / bytesA || count > UINT32_MAX / bytesB)
        {
            return false;
        }

        // 入力が場の画素を借りていてもよいように、場を変える前に複製する。
        Container::VariableArray<BakedChunk> staged;
        Container::VariableArray<BakedChunk*> batch;
        staged.reserve(last.size());
        batch.reserve(last.size());
        for (const auto& [key, update] : last)
        {
            auto& chunk = staged.emplace_back();
            chunk.Coord = update.Coord;
            if (!update.bRemove)
            {
                chunk.LayerA.assign(update.LayerA.begin(), update.LayerA.end());
                chunk.LayerB.assign(update.LayerB.begin(), update.LayerB.end());
            }
            batch.push_back(&chunk);
        }

        // 画面に出る前の読み込みで使うため、ここでは件数を制限しない。
        bool bChanged;
        if (!ApplyBatch(batch, bChanged))
        {
            return false;
        }
        for (auto& chunk : staged)
        {
            const uint64_t key = ChunkKey(chunk.Coord);
            const auto it = m_Baked.find(key);
            if (it != m_Baked.end())
            {
                m_Current.erase(&it->second);
                m_Next.erase(&it->second);
            }
            if (chunk.LayerA.empty())
            {
                m_Baked.erase(key);
            }
            else
            {
                m_Baked.insert_or_assign(key, std::move(chunk));
            }
        }
        return true;
    }

    void GrassVegetationApplier::Queue(BakedChunk& chunk)
    {
        // 毎フレーム植生が変わっても、見えているチャンクがいつまでも後回しにならないようにする。
        if (!m_Current.contains(&chunk))
        {
            m_Next.insert(&chunk);
        }
    }

    void GrassVegetationApplier::QueueOverlapping(VegetationChunkCoord coord)
    {
        const double size = m_State.GetConfig().ChunkSizeMeters;
        const AxisRange xs = GrassRange(coord.X, size, m_Field.GetDesc());
        const AxisRange zs = GrassRange(coord.Z, size, m_Field.GetDesc());
        const size_t width = static_cast<size_t>(xs.End - xs.Begin);
        const size_t height = static_cast<size_t>(zs.End - zs.Begin);
        if (!width || !height)
        {
            return;
        }

        // 両軸が int32 の全域を覆う場合も、面積を掛け算せずに比べる。
        if (width > m_Baked.size() / height)
        {
            for (auto& [key, chunk] : m_Baked)
            {
                if (xs.Contains(chunk.Coord.X) && zs.Contains(chunk.Coord.Z))
                {
                    Queue(chunk);
                }
            }
            return;
        }
        for (int64_t z = zs.Begin; z < zs.End; ++z)
        {
            for (int64_t x = xs.Begin; x < xs.End; ++x)
            {
                const auto it = m_Baked.find(ChunkKey({static_cast<int32_t>(x), static_cast<int32_t>(z)}));
                if (it != m_Baked.end())
                {
                    Queue(it->second);
                }
            }
        }
    }

    bool GrassVegetationApplier::CollectPending()
    {
        Container::VariableArray<VegetationChunkCoord> changes;
        const bool bReviewAll = m_State.CollectChanges(VegetationKind::Grass, m_Cursor, changes);
        // 草の割合が一度も変わっていなければ、控えも待ちの組も調べない。
        if (m_Cursor.Revision == 0)
        {
            return false;
        }
        if (bReviewAll)
        {
            // 見直し後も反映が必要なチャンクは今の組に残す。
            m_Next.clear();
            for (auto& [key, chunk] : m_Baked)
            {
                if (chunk.bModified || !IsUniformOne(chunk.Coord, m_Field.GetDesc(), m_State))
                {
                    Queue(chunk);
                }
                else
                {
                    m_Current.erase(&chunk);
                }
            }
        }
        else
        {
            for (const auto& coord : changes)
            {
                QueueOverlapping(coord);
            }
        }
        return !m_Current.empty() || !m_Next.empty();
    }

    bool GrassVegetationApplier::ApplyPending(const GrassVegetationApplySettings& settings, const GrassVegetationView* pView)
    {
        if (m_Current.empty())
        {
            m_Current.swap(m_Next);
        }
        if (m_Current.empty())
        {
            return false;
        }

        struct Candidate
        {
            BakedChunk* pChunk;
            bool bHidden = false;
            double DistanceSquared = 0;
        };
        Container::VariableArray<Candidate> candidates;
        candidates.reserve(m_Current.size());
        const double size = m_Field.GetDesc().ChunkSizeMeters;
        for (BakedChunk* pChunk : m_Current)
        {
            Candidate candidate{pChunk};
            if (settings.bHiddenChunksFirst && pView)
            {
                const auto coord = pChunk->Coord;
                candidate.bHidden = IsHidden(coord, size, *pView);
                const double dx = (coord.X + 0.5) * size - pView->CameraPosition.x;
                const double dz = (coord.Z + 0.5) * size - pView->CameraPosition.z;
                if (std::isfinite(dx) && std::isfinite(dz))
                {
                    candidate.DistanceSquared = dx * dx + dz * dz;
                }
            }
            candidates.push_back(candidate);
        }

        const size_t count = settings.MaxChunksPerFrame == 0 ? candidates.size() :
            std::min<size_t>(settings.MaxChunksPerFrame, candidates.size());
        std::partial_sort(candidates.begin(), candidates.begin() + count, candidates.end(),
            [](const Candidate& a, const Candidate& b)
        {
            if (a.bHidden != b.bHidden)
            {
                return a.bHidden;
            }
            if (a.DistanceSquared != b.DistanceSquared)
            {
                return a.bHidden ? a.DistanceSquared < b.DistanceSquared : a.DistanceSquared > b.DistanceSquared;
            }
            const auto lhs = a.pChunk->Coord;
            const auto rhs = b.pChunk->Coord;
            return lhs.Z != rhs.Z ? lhs.Z < rhs.Z : lhs.X < rhs.X;
        });

        // 同じ画素や反映失敗も処理済みとし、次の変更通知まで繰り返さない。
        Container::VariableArray<BakedChunk*> batch;
        batch.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            batch.push_back(candidates[i].pChunk);
            m_Current.erase(candidates[i].pChunk);
        }
        bool bChanged;
        return ApplyBatch(batch, bChanged) && bChanged;
    }

    bool GrassVegetationApplier::ApplyBatch(Container::Span<BakedChunk*> chunks, bool& bChanged)
    {
        PixelWorkspace workspace;
        // 各層を一度だけ確保し、ApplyChunks が読み終えるまで Span の参照先を保つ。
        workspace.Layers.reserve(chunks.size());
        Container::VariableArray<GrassChunkUpdate> updates;
        Container::VariableArray<BakedChunk*> toggled;
        for (BakedChunk* pChunk : chunks)
        {
            GrassChunkUpdate update{pChunk->Coord, pChunk->LayerA, pChunk->LayerB, pChunk->LayerA.empty()};
            bool bModified = false;
            if (!update.bRemove && !IsUniformOne(update.Coord, m_Field.GetDesc(), m_State))
            {
                bModified = workspace.Scale(update, m_Field.GetDesc(), m_State);
            }
            if (bModified != pChunk->bModified)
            {
                toggled.push_back(pChunk);
            }
            if (Differs(m_Field, update))
            {
                updates.push_back(update);
            }
        }
        bChanged = !updates.empty();
        if (bChanged && !m_Field.ApplyChunks(updates))
        {
            LOG_ERROR("草の割合を場に反映できませんでした。");
            return false;
        }
        for (BakedChunk* pChunk : toggled)
        {
            pChunk->bModified = !pChunk->bModified;
        }
        return true;
    }
} // namespace NorvesLib::Core::Vegetation
