#include "Vegetation/GrassField.h"

#include "Rendering/GrassGenerateReference.h"
#include "Vegetation/DrynessMap.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        std::atomic<uint64_t> g_NextFieldId{1};
        constexpr uint32_t InvalidPixelOffset = UINT32_MAX;

        float Saturate(float value)
        {
            return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
        }

        float Lerp(float a, float b, float fraction)
        {
            return a + (b - a) * fraction;
        }

        int32_t ClampPixel(int32_t value, uint32_t resolution)
        {
            if (value < 0)
            {
                return 0;
            }
            const int32_t last = static_cast<int32_t>(resolution - 1);
            return value > last ? last : value;
        }

        bool IsValidResolution(uint32_t resolution)
        {
            // 描画データのバイト位置で表せる大きさに制限し、積のオーバーフローも避ける。
            return resolution > 0 && static_cast<uint64_t>(resolution) * resolution <= UINT32_MAX / 4;
        }

        uint32_t LayerBytes(uint32_t resolution)
        {
            return resolution * resolution * 4;
        }

        bool RenderChunkLess(const Rendering::GrassFieldChunkRenderData& left,
                             const Rendering::GrassFieldChunkRenderData& right)
        {
            return left.ChunkZ < right.ChunkZ || (left.ChunkZ == right.ChunkZ && left.ChunkX < right.ChunkX);
        }

        void CopyColor(const Math::Vector3& color, float (&outColor)[4])
        {
            outColor[0] = color.x;
            outColor[1] = color.y;
            outColor[2] = color.z;
            outColor[3] = 0.0f;
        }
    } // namespace

    float ComputeEffectiveWetness(float globalWetness, float moistureBias)
    {
        return Saturate(globalWetness * (0.6f + 0.8f * moistureBias));
    }

    GrassField::GrassField(const GrassFieldDesc& desc)
        : m_Desc(desc)
        , m_FieldId(g_NextFieldId.fetch_add(1, std::memory_order_relaxed))
    {
    }

    const GrassFieldDesc& GrassField::GetDesc() const
    {
        return m_Desc;
    }

    uint64_t GrassField::MakeChunkKey(GrassChunkCoord coord)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(coord.X)) << 32) |
               static_cast<uint32_t>(coord.Z);
    }

    void GrassField::PruneSnapshots()
    {
        const auto end = std::remove_if(m_Snapshots.begin(), m_Snapshots.end(), [](const Snapshot& snapshot)
        {
            return snapshot.Owner.expired();
        });
        if (end != m_Snapshots.end())
        {
            // expired() だけでは別スレッドの読み終わりと区画への次の書き込みの順序が保証されない。
            std::atomic_thread_fence(std::memory_order_acquire);
            m_Snapshots.erase(end, m_Snapshots.end());
        }
    }

    void GrassField::ReclaimSlots()
    {
        PruneSnapshots();
        const auto reclaim = [this](const RetiredSlot& slot)
        {
            // 書いた後から手放すまでに作った写しだけが、この区画を参照する。
            const auto first = std::upper_bound(m_Snapshots.begin(), m_Snapshots.end(), slot.WrittenAt,
                [](uint64_t serial, const Snapshot& snapshot)
                {
                    return serial < snapshot.Serial;
                });
            if (first != m_Snapshots.end() && first->Serial <= slot.RetiredAt)
            {
                return false;
            }
            m_FreeSlots.push_back(slot.Slot);
            return true;
        };
        m_RetiredSlots.erase(std::remove_if(m_RetiredSlots.begin(), m_RetiredSlots.end(), reclaim),
                             m_RetiredSlots.end());
    }

    bool GrassField::IsSlotVisible(const Chunk& chunk) const
    {
        return !m_Snapshots.empty() && m_Snapshots.back().Serial > chunk.WrittenAt;
    }

    void GrassField::RebuildStorage(uint32_t chunkCount)
    {
        const uint32_t bytesA = LayerBytes(m_Desc.LayerAResolution);
        const uint32_t bytesB = LayerBytes(m_Desc.LayerBResolution);
        const uint32_t maxSlots = UINT32_MAX / std::max(bytesA, bytesB);
        const uint32_t spare = m_Pixels ? std::max(m_Desc.SpareChunkSlots, chunkCount / 2) : m_Desc.SpareChunkSlots;
        const uint32_t capacity = chunkCount + std::min(spare, maxSlots - chunkCount);
        auto pixels = Container::MakeShared<PixelStorage>();
        pixels->LayerA.resize(capacity * bytesA);
        pixels->LayerB.resize(capacity * bytesB);

        // 旧区画から新たな位置を引けるようにして、座標のハッシュを全件引き直さずに詰める。
        if (m_Pixels)
        {
            Container::VariableArray<uint32_t> newSlots(m_Pixels->LayerA.size() / bytesA);
            uint32_t slot = 0;
            for (auto& entry : m_RenderChunks)
            {
                newSlots[entry.LayerBByteOffset / bytesB] = slot;
                if (entry.LayerAByteOffset != InvalidPixelOffset)
                {
                    std::memcpy(pixels->LayerA.data() + slot * bytesA,
                                m_Pixels->LayerA.data() + entry.LayerAByteOffset, bytesA);
                    std::memcpy(pixels->LayerB.data() + slot * bytesB,
                                m_Pixels->LayerB.data() + entry.LayerBByteOffset, bytesB);
                }
                entry.LayerAByteOffset = slot * bytesA;
                entry.LayerBByteOffset = slot * bytesB;
                ++slot;
            }
            for (auto& [key, chunk] : m_Chunks)
            {
                chunk.Slot = newSlots[chunk.Slot];
                chunk.WrittenAt = m_SnapshotSerial;
            }
        }
        m_Pixels = std::move(pixels);
        m_Snapshots.clear();
        m_RetiredSlots.clear();
        m_FreeSlots.clear();
        m_FreeSlots.reserve(capacity);
        for (uint32_t i = capacity; i > m_Chunks.size(); --i)
        {
            m_FreeSlots.push_back(i - 1);
        }
    }

    Rendering::GrassFieldChunkRenderData& GrassField::FindRenderChunk(GrassChunkCoord coord)
    {
        const Rendering::GrassFieldChunkRenderData key{coord.X, coord.Z};
        return *std::lower_bound(m_RenderChunks.begin(), m_RenderChunks.end(), key, RenderChunkLess);
    }

    void GrassField::MergeRenderChunks(Container::VariableArray<Rendering::GrassFieldChunkRenderData>& added)
    {
        if (added.empty())
        {
            return;
        }
        std::sort(added.begin(), added.end(), RenderChunkLess);
        if (m_RenderChunks.empty())
        {
            m_RenderChunks.swap(added);
            return;
        }
        const size_t previousCount = m_RenderChunks.size();
        m_RenderChunks.insert(m_RenderChunks.end(), added.begin(), added.end());
        std::inplace_merge(m_RenderChunks.begin(), m_RenderChunks.begin() + previousCount, m_RenderChunks.end(),
                           RenderChunkLess);
    }

    bool GrassField::SetChunk(GrassChunkCoord coord, Container::Span<const uint8_t> layerA,
                              Container::Span<const uint8_t> layerB)
    {
        const GrassChunkUpdate update{coord, layerA, layerB};
        return ApplyChunks({&update, 1});
    }

    bool GrassField::ApplyChunks(Container::Span<const GrassChunkUpdate> updates)
    {
        if (updates.empty())
        {
            return true;
        }
        if (updates.data() == nullptr || !std::isfinite(m_Desc.ChunkSizeMeters) || m_Desc.ChunkSizeMeters <= 0.0f ||
            !IsValidResolution(m_Desc.LayerAResolution) || !IsValidResolution(m_Desc.LayerBResolution))
        {
            return false;
        }
        if (m_Desc.ChunkSizeMeters / static_cast<float>(m_Desc.LayerAResolution) <= 0.0f ||
            m_Desc.ChunkSizeMeters / static_cast<float>(m_Desc.LayerBResolution) <= 0.0f)
        {
            return false;
        }
        const uint32_t layerABytes = LayerBytes(m_Desc.LayerAResolution);
        const uint32_t layerBBytes = LayerBytes(m_Desc.LayerBResolution);

        // 上書きされる指定も検査する。途中で除去した座標は、同じ画素を入れ直しても新しい版にする。
        struct PendingChunk
        {
            const GrassChunkUpdate* Pixels = nullptr;
            Rendering::GrassFieldChunkRenderData* RenderChunk = nullptr;
            bool bRemoved = false;
        };
        Container::UnorderedMap<uint64_t, PendingChunk> pending;
        for (const GrassChunkUpdate& update : updates)
        {
            bool bHasGrass = false;
            if (!update.bRemove)
            {
                if (update.LayerA.size() != layerABytes || update.LayerB.size() != layerBBytes ||
                    update.LayerA.data() == nullptr || update.LayerB.data() == nullptr)
                {
                    return false;
                }
                for (uint64_t offset = 0; offset < layerABytes; offset += 4)
                {
                    if (update.LayerA[offset + 3] > 63)
                    {
                        return false;
                    }
                    bHasGrass = bHasGrass || update.LayerA[offset] != 0;
                }
            }
            PendingChunk& entry = pending[MakeChunkKey(update.Coord)];
            entry.Pixels = bHasGrass ? &update : nullptr;
            entry.bRemoved = entry.bRemoved || !bHasGrass;
        }

        // 同じ一覧の中で追加が除去より先に来ても、上限は最終的な件数にだけ適用する。
        uint64_t chunkCount = m_Chunks.size();
        for (const auto& [key, entry] : pending)
        {
            if (m_Chunks.contains(key))
            {
                --chunkCount;
            }
            if (entry.Pixels)
            {
                ++chunkCount;
            }
        }
        if (chunkCount > UINT32_MAX / layerABytes || chunkCount > UINT32_MAX / layerBBytes)
        {
            return false;
        }

        ++m_Revision;
        bool bErased = false;
        for (const auto& [key, entry] : pending)
        {
            if (entry.Pixels)
            {
                continue;
            }
            const auto it = m_Chunks.find(key);
            if (it != m_Chunks.end())
            {
                const Chunk& chunk = it->second;
                m_RetiredSlots.push_back({chunk.Slot, chunk.WrittenAt, m_SnapshotSerial});
                // 先頭位置になり得ない値を印にし、一覧を詰めるのは一括で済ませる。
                FindRenderChunk(chunk.Coord).LayerAByteOffset = InvalidPixelOffset;
                m_Chunks.erase(it);
                bErased = true;
            }
        }
        if (bErased)
        {
            const auto removed = [](const Rendering::GrassFieldChunkRenderData& chunk)
            {
                return chunk.LayerAByteOffset == InvalidPixelOffset;
            };
            m_RenderChunks.erase(std::remove_if(m_RenderChunks.begin(), m_RenderChunks.end(), removed),
                                 m_RenderChunks.end());
        }

        ReclaimSlots();
        size_t needed = 0;
        for (auto& [key, entry] : pending)
        {
            if (!entry.Pixels)
            {
                continue;
            }
            const auto it = m_Chunks.find(key);
            if (it == m_Chunks.end())
            {
                ++needed;
                continue;
            }
            Chunk& chunk = it->second;
            const GrassChunkUpdate& update = *entry.Pixels;
            const uint8_t* previousA = m_Pixels->LayerA.data() + chunk.Slot * layerABytes;
            const uint8_t* previousB = m_Pixels->LayerB.data() + chunk.Slot * layerBBytes;
            if (std::memcmp(previousA, update.LayerA.data(), layerABytes) == 0 &&
                std::memcmp(previousB, update.LayerB.data(), layerBBytes) == 0)
            {
                if (entry.bRemoved)
                {
                    chunk.ContentRevision = m_Revision;
                    FindRenderChunk(chunk.Coord).ContentRevision = m_Revision;
                }
                entry.Pixels = nullptr;
                continue;
            }
            // 作り直すときも、差し替える画素は写さない。旧区画を引くために LayerB の位置は残す。
            entry.RenderChunk = &FindRenderChunk(chunk.Coord);
            entry.RenderChunk->LayerAByteOffset = InvalidPixelOffset;
            if (IsSlotVisible(chunk))
            {
                ++needed;
            }
        }
        if (needed > m_FreeSlots.size())
        {
            RebuildStorage(static_cast<uint32_t>(chunkCount));
        }

        Container::VariableArray<Rendering::GrassFieldChunkRenderData> added;
        added.reserve(chunkCount - m_Chunks.size());
        for (const auto& [key, entry] : pending)
        {
            if (!entry.Pixels)
            {
                continue;
            }
            const GrassChunkUpdate& update = *entry.Pixels;
            const auto [it, bAdded] = m_Chunks.try_emplace(key);
            Chunk& chunk = it->second;
            if (bAdded || IsSlotVisible(chunk))
            {
                if (!bAdded)
                {
                    m_RetiredSlots.push_back({chunk.Slot, chunk.WrittenAt, m_SnapshotSerial});
                }
                chunk.Slot = m_FreeSlots.back();
                m_FreeSlots.pop_back();
            }
            chunk.Coord = update.Coord;
            chunk.ContentRevision = m_Revision;
            chunk.WrittenAt = m_SnapshotSerial;
            const uint32_t offsetA = chunk.Slot * layerABytes;
            const uint32_t offsetB = chunk.Slot * layerBBytes;
            std::memcpy(m_Pixels->LayerA.data() + offsetA, update.LayerA.data(), layerABytes);
            // LayerB の A は基礎の枯れ度（cook が地形の枯れ草を写す）なのでそのまま保つ。
            std::memcpy(m_Pixels->LayerB.data() + offsetB, update.LayerB.data(), layerBBytes);
            const Rendering::GrassFieldChunkRenderData renderChunk{
                chunk.Coord.X, chunk.Coord.Z, offsetA, offsetB, chunk.ContentRevision};
            if (bAdded)
            {
                added.push_back(renderChunk);
            }
            else
            {
                *entry.RenderChunk = renderChunk;
            }
        }
        MergeRenderChunks(added);
        return true;
    }

    bool GrassField::RemoveChunk(GrassChunkCoord coord)
    {
        if (!HasChunk(coord))
        {
            ++m_Revision;
            return false;
        }
        const GrassChunkUpdate update{coord, {}, {}, true};
        return ApplyChunks({&update, 1});
    }

    bool GrassField::HasChunk(GrassChunkCoord coord) const
    {
        return FindChunk(coord) != nullptr;
    }

    uint32_t GrassField::GetChunkCount() const
    {
        return static_cast<uint32_t>(m_Chunks.size());
    }

    void GrassField::SetSpeciesTable(const GrassSpeciesTable& table)
    {
        m_SpeciesTable = table;
        m_SpeciesRevision = ++m_Revision;
    }

    const GrassSpeciesTable& GrassField::GetSpeciesTable() const
    {
        return m_SpeciesTable;
    }

    void GrassField::SetGroundHeightSource(const IGroundHeightSource* pSource)
    {
        m_pGroundHeightSource = pSource;
    }

    uint64_t GrassField::GetRevision() const
    {
        return m_Revision;
    }

    uint64_t GrassField::GetChunkRevision(GrassChunkCoord coord) const
    {
        const Chunk* chunk = FindChunk(coord);
        return chunk ? chunk->ContentRevision : 0;
    }

    const GrassField::Chunk* GrassField::FindChunk(GrassChunkCoord coord) const
    {
        const auto it = m_Chunks.find(MakeChunkKey(coord));
        return it == m_Chunks.end() ? nullptr : &it->second;
    }

    bool GrassField::TryGetChunkCoord(float x, float z, GrassChunkCoord& outCoord) const
    {
        if (!std::isfinite(x) || !std::isfinite(z) ||
            !std::isfinite(m_Desc.ChunkSizeMeters) || m_Desc.ChunkSizeMeters <= 0.0f)
        {
            return false;
        }
        const double chunkX = std::floor(static_cast<double>(x) / m_Desc.ChunkSizeMeters);
        const double chunkZ = std::floor(static_cast<double>(z) / m_Desc.ChunkSizeMeters);
        if (chunkX < INT32_MIN || chunkX > INT32_MAX || chunkZ < INT32_MIN || chunkZ > INT32_MAX)
        {
            return false;
        }
        outCoord = {static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ)};
        return true;
    }

    // 世界の画素を読み、欠損時は −X、+X、−Z、+Z、−X−Z、+X−Z、−X+Z、+X+Z の順に探す。
    // 代用を世界座標だけで決めて凹んだ角でも一致させ、片側だけ欠けた縁では縁の画素へ寄せる。
    const uint8_t* GrassField::ReadPixel(const Chunk& chunk, int32_t pixelX, int32_t pixelZ,
                                        bool bLayerA) const
    {
        const uint32_t resolution = bLayerA ? m_Desc.LayerAResolution : m_Desc.LayerBResolution;
        const int64_t size = static_cast<int64_t>(resolution);
        const int64_t gx = static_cast<int64_t>(chunk.Coord.X) * size + pixelX;
        const int64_t gz = static_cast<int64_t>(chunk.Coord.Z) * size + pixelZ;
        const auto readWorldPixel = [this, size, resolution, bLayerA](int64_t x, int64_t z) -> const uint8_t*
        {
            // 負の余りがある場合は商を下げ、負座標でもチャンク内の画素を非負にする。
            const int64_t chunkX = x / size - (x % size < 0 ? 1 : 0);
            const int64_t chunkZ = z / size - (z % size < 0 ? 1 : 0);
            if (chunkX < INT32_MIN || chunkX > INT32_MAX || chunkZ < INT32_MIN || chunkZ > INT32_MAX)
            {
                return nullptr;
            }
            const Chunk* pSource = FindChunk({static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ)});
            if (pSource == nullptr)
            {
                return nullptr;
            }
            const uint64_t sourceX = static_cast<uint64_t>(x - chunkX * size);
            const uint64_t sourceZ = static_cast<uint64_t>(z - chunkZ * size);
            const auto& pixels = bLayerA ? m_Pixels->LayerA : m_Pixels->LayerB;
            return pixels.data() + pSource->Slot * LayerBytes(resolution) + (sourceZ * resolution + sourceX) * 4;
        };
        if (const uint8_t* pPixel = readWorldPixel(gx, gz))
        {
            return pPixel;
        }
        const int32_t neighbors[][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1},
                                         {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
        for (const auto& neighbor : neighbors)
        {
            if (const uint8_t* pPixel = readWorldPixel(gx + neighbor[0], gz + neighbor[1]))
            {
                return pPixel;
            }
        }

        // 双線形補間の読取りでは元のチャンクが近傍にあるが、範囲外の呼出しにも安全に備える。
        const auto& pixels = bLayerA ? m_Pixels->LayerA : m_Pixels->LayerB;
        const uint64_t offset = (static_cast<uint64_t>(ClampPixel(pixelZ, resolution)) * resolution +
                                 ClampPixel(pixelX, resolution)) * 4;
        return pixels.data() + chunk.Slot * LayerBytes(resolution) + offset;
    }

    Math::Vector3 GrassField::SampleLayer(const Chunk& chunk, float localX, float localZ, bool bLayerA,
                                         float* pOutAlpha) const
    {
        const uint32_t resolution = bLayerA ? m_Desc.LayerAResolution : m_Desc.LayerBResolution;
        const float pixelWidth = m_Desc.ChunkSizeMeters / static_cast<float>(resolution);
        const float u = localX / pixelWidth - 0.5f;
        const float v = localZ / pixelWidth - 0.5f;
        const int32_t i = static_cast<int32_t>(std::floor(u));
        const int32_t j = static_cast<int32_t>(std::floor(v));
        const float fractionX = u - static_cast<float>(i);
        const float fractionZ = v - static_cast<float>(j);
        const uint8_t* p00 = ReadPixel(chunk, i, j, bLayerA);
        const uint8_t* p10 = ReadPixel(chunk, i + 1, j, bLayerA);
        const uint8_t* p01 = ReadPixel(chunk, i, j + 1, bLayerA);
        const uint8_t* p11 = ReadPixel(chunk, i + 1, j + 1, bLayerA);

        // 隣接の有無によらず、各成分を X、Z の順で同じ演算列により補間する。
        float channels[4];
        const uint32_t channelCount = pOutAlpha ? 4u : 3u;
        for (uint32_t channel = 0; channel < channelCount; ++channel)
        {
            const float row0 = Lerp(static_cast<float>(p00[channel]), static_cast<float>(p10[channel]), fractionX);
            const float row1 = Lerp(static_cast<float>(p01[channel]), static_cast<float>(p11[channel]), fractionX);
            channels[channel] = Lerp(row0, row1, fractionZ);
        }
        if (pOutAlpha)
        {
            *pOutAlpha = channels[3] * Rendering::kGrassInv255;
        }
        return Math::Vector3(channels[0], channels[1], channels[2]);
    }

    GrassSample GrassField::Sample(float x, float z) const
    {
        return SampleInternal(x, z, nullptr);
    }

    GrassSample GrassField::SampleInternal(float x, float z, float* pOutBaseDryness) const
    {
        if (pOutBaseDryness)
        {
            *pOutBaseDryness = 0.0f;
        }
        GrassSample sample;
        GrassChunkCoord coord;
        if (!TryGetChunkCoord(x, z, coord))
        {
            return sample;
        }
        const Chunk* pChunk = FindChunk(coord);
        if (pChunk == nullptr)
        {
            return sample;
        }

        // 大きな座標でも原点の丸めで画素範囲を逸脱しないよう、差を取ってから float に戻す。
        const float localX = static_cast<float>(static_cast<double>(x) -
                                                static_cast<double>(coord.X) * m_Desc.ChunkSizeMeters);
        const float localZ = static_cast<float>(static_cast<double>(z) -
                                                static_cast<double>(coord.Z) * m_Desc.ChunkSizeMeters);
        const Math::Vector3 layerA = SampleLayer(*pChunk, localX, localZ, true);
        const float pixelWidth = m_Desc.ChunkSizeMeters / static_cast<float>(m_Desc.LayerAResolution);
        const int32_t pixelX = ClampPixel(static_cast<int32_t>(std::floor(localX / pixelWidth)), m_Desc.LayerAResolution);
        const int32_t pixelZ = ClampPixel(static_cast<int32_t>(std::floor(localZ / pixelWidth)), m_Desc.LayerAResolution);
        const uint64_t offset = (static_cast<uint64_t>(pixelZ) * m_Desc.LayerAResolution + pixelX) * 4;
        sample.bValid = true;
        sample.Density = layerA.x / 255.0f;
        sample.Moisture = layerA.z / 255.0f;
        sample.SpeciesId = m_Pixels->LayerA[pChunk->Slot * LayerBytes(m_Desc.LayerAResolution) + offset + 3];
        const GrassSpecies* pSpecies = m_SpeciesTable.Find(sample.SpeciesId);
        if (sample.Density > 0.0f && pSpecies != nullptr)
        {
            sample.HeightMeters = Lerp(pSpecies->HeightMinMeters, pSpecies->HeightMaxMeters, layerA.y / 255.0f);
        }
        const Math::Vector3 layerB = SampleLayer(*pChunk, localX, localZ, false, pOutBaseDryness);
        sample.Tint = Math::Vector3(layerB.x / 128.0f, layerB.y / 128.0f, layerB.z / 128.0f);
        return sample;
    }

    float GrassField::GetGroundHeight(float x, float z) const
    {
        const IGroundHeightSource* pSource = m_pGroundHeightSource != nullptr ? m_pGroundHeightSource : &m_DefaultGround;
        return pSource->GetGroundHeight(x, z);
    }

    float GrassField::QueryTopHeight(float x, float z) const
    {
        return GetGroundHeight(x, z) + Sample(x, z).HeightMeters;
    }

    float GrassField::QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b) const
    {
        return QueryOcclusion(a, b, 0.5f, nullptr);
    }

    float GrassField::QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                                    const DrynessMap* pDryness) const
    {
        return std::exp(-QueryOpticalDepth(a, b, stepMeters, pDryness));
    }

    float GrassField::QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                                    const DrynessMap* pDryness, float opacityScale, float* pOutMaxTopHeight) const
    {
        const float tau = QueryOpticalDepth(a, b, stepMeters, pDryness, pOutMaxTopHeight);
        if (!std::isfinite(opacityScale) || opacityScale < 0.0f)
        {
            opacityScale = 1.0f;
        }
        if (opacityScale == 0.0f)
        {
            return 1.0f;
        }
        if (std::isnan(tau))
        {
            return 0.0f;
        }
        return std::exp(-std::max(0.0f, tau) * opacityScale);
    }

    float GrassField::QueryOpticalDepth(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                                        const DrynessMap* pDryness, float* pOutMaxTopHeight) const
    {
        if (pOutMaxTopHeight)
        {
            *pOutMaxTopHeight = -std::numeric_limits<float>::infinity();
        }
        if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
            !std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.z))
        {
            return 0.0f;
        }
        const Math::Vector3 delta = b - a;
        const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (!std::isfinite(length) || length == 0.0f)
        {
            return 0.0f;
        }
        if (!std::isfinite(stepMeters) || stepMeters <= 0.0f)
        {
            stepMeters = 0.5f;
        }
        // 指定の刻みで積分回数が上限を超えるときは、刻みを伸ばして区間全体を覆う。
        constexpr uint64_t MaxOcclusionSteps = 1u << 20;
        const double stepCount = std::ceil(static_cast<double>(length) / static_cast<double>(stepMeters));
        const uint64_t limitedCount = stepCount >= static_cast<double>(MaxOcclusionSteps) ?
            MaxOcclusionSteps : static_cast<uint64_t>(stepCount);
        const uint64_t count = limitedCount > 0 ? limitedCount : 1;
        const float stepLength = length / static_cast<float>(count);
        float tau = 0.0f;
        for (uint64_t index = 0; index < count; ++index)
        {
            const float fraction = (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
            const Math::Vector3 point = a + delta * fraction;
            float baseDryness = 0.0f;
            const GrassSample sample = SampleInternal(point.x, point.z, pDryness ? &baseDryness : nullptr);
            const GrassSpecies* pSpecies = m_SpeciesTable.Find(sample.SpeciesId);
            float height = sample.HeightMeters;
            float density = sample.Density;
            if (pDryness && pSpecies)
            {
                const float fieldDryness = pDryness->Sample(point.x, point.z);
                const float dryness = Rendering::GrassEffectiveDryness(fieldDryness, baseDryness);
                if (dryness > 0.0f)
                {
                    density *= Rendering::GrassLerp(1.0f, pSpecies->Dryness.DensityScale, dryness);
                    height *= Rendering::GrassLerp(1.0f, pSpecies->Dryness.HeightScale, dryness);
                }
            }
            const float groundHeight = GetGroundHeight(point.x, point.z);
            const float above = point.y - groundHeight;
            if (height > 0.0f && pSpecies != nullptr)
            {
                const float sigma = density * pSpecies->Opacity * Saturate((height - above) / height);
                tau += sigma * stepLength;
                if (pOutMaxTopHeight && density > 0.0f)
                {
                    *pOutMaxTopHeight = std::max(*pOutMaxTopHeight, groundHeight + height);
                }
            }
        }
        return tau;
    }

    GrassSurface GrassField::QuerySurface(float x, float z) const
    {
        const GrassSample sample = Sample(x, z);
        return {sample.bValid, sample.SpeciesId, sample.Moisture};
    }

    float GrassField::GetCameraClearance(const Math::Vector3& position) const
    {
        return Sample(position.x, position.z).HeightMeters;
    }

    bool GrassField::ComputeUndergrowthLayout(Rendering::SkyOcclusionFieldLayout& outLayout,
        float texelMeters, uint32_t maxResolution) const
    {
        if (m_Chunks.empty() || !std::isfinite(m_Desc.ChunkSizeMeters) || m_Desc.ChunkSizeMeters <= 0.0f ||
            !std::isfinite(texelMeters) || texelMeters <= 0.0f || maxResolution == 0u)
        {
            return false;
        }

        int32_t minChunkX = INT32_MAX;
        int32_t minChunkZ = INT32_MAX;
        int32_t maxChunkX = INT32_MIN;
        int32_t maxChunkZ = INT32_MIN;
        for (const auto& entry : m_Chunks)
        {
            const GrassChunkCoord coord = entry.second.Coord;
            minChunkX = std::min(minChunkX, coord.X);
            minChunkZ = std::min(minChunkZ, coord.Z);
            maxChunkX = std::max(maxChunkX, coord.X);
            maxChunkZ = std::max(maxChunkZ, coord.Z);
        }

        const double minX = static_cast<double>(minChunkX) * m_Desc.ChunkSizeMeters;
        const double minZ = static_cast<double>(minChunkZ) * m_Desc.ChunkSizeMeters;
        const double maxX = static_cast<double>(static_cast<int64_t>(maxChunkX) + 1) * m_Desc.ChunkSizeMeters;
        const double maxZ = static_cast<double>(static_cast<int64_t>(maxChunkZ) + 1) * m_Desc.ChunkSizeMeters;
        const double maxFloat = std::numeric_limits<float>::max();
        if (std::abs(minX) > maxFloat || std::abs(minZ) > maxFloat ||
            std::abs(maxX) > maxFloat || std::abs(maxZ) > maxFloat)
        {
            return false;
        }

        Rendering::SkyOcclusionFieldLayout layout{};
        layout.OriginX = static_cast<float>(minX);
        layout.OriginZ = static_cast<float>(minZ);
        // 丸めで最小の角が内側に入らないよう、必要な場合だけ外側へ寄せる。
        if (static_cast<double>(layout.OriginX) > minX)
        {
            layout.OriginX = std::nextafter(layout.OriginX, -std::numeric_limits<float>::infinity());
        }
        if (static_cast<double>(layout.OriginZ) > minZ)
        {
            layout.OriginZ = std::nextafter(layout.OriginZ, -std::numeric_limits<float>::infinity());
        }
        if (!std::isfinite(layout.OriginX) || !std::isfinite(layout.OriginZ))
        {
            return false;
        }

        const double extentX = maxX - layout.OriginX;
        const double extentZ = maxZ - layout.OriginZ;
        const uint32_t resolutionLimit = std::min(maxResolution, 8192u);
        const double requiredTexelMeters = std::max(static_cast<double>(texelMeters),
            std::max(extentX, extentZ) / static_cast<double>(resolutionLimit));
        if (!std::isfinite(requiredTexelMeters) || requiredTexelMeters > maxFloat)
        {
            return false;
        }
        layout.TexelMeters = static_cast<float>(requiredTexelMeters);
        // 格子の右端が範囲の内側にならず、指定された解像度も超えないようにする。
        if (static_cast<double>(layout.TexelMeters) < requiredTexelMeters)
        {
            layout.TexelMeters = std::nextafter(layout.TexelMeters, std::numeric_limits<float>::infinity());
        }
        if (!std::isfinite(layout.TexelMeters))
        {
            return false;
        }
        const double width = std::ceil(extentX / layout.TexelMeters);
        const double height = std::ceil(extentZ / layout.TexelMeters);
        if (width < 1.0 || height < 1.0 || width > resolutionLimit || height > resolutionLimit)
        {
            return false;
        }
        layout.Width = static_cast<uint32_t>(width);
        layout.Height = static_cast<uint32_t>(height);
        if (!Rendering::IsValidSkyOcclusionFieldLayout(layout))
        {
            return false;
        }

        outLayout = layout;
        return true;
    }

    void GrassField::FillUndergrowth(const Rendering::SkyOcclusionFieldLayout& layout,
        Container::Span<Rendering::SkyOcclusionUndergrowthTexel> texels, UndergrowthRect rect) const
    {
        const double maxFloat = std::numeric_limits<float>::max();
        for (uint32_t j = rect.BeginZ; j < rect.EndZ; ++j)
        {
            const double z = static_cast<double>(layout.OriginZ) + (static_cast<double>(j) + 0.5) * layout.TexelMeters;
            for (uint32_t i = rect.BeginX; i < rect.EndX; ++i)
            {
                const double x = static_cast<double>(layout.OriginX) + (static_cast<double>(i) + 0.5) * layout.TexelMeters;
                if (std::abs(x) > maxFloat || std::abs(z) > maxFloat)
                {
                    continue;
                }
                const GrassSample sample = Sample(static_cast<float>(x), static_cast<float>(z));
                texels[static_cast<size_t>(j) * layout.Width + i] =
                    Rendering::ComputeSkyOcclusionUndergrowthLayer(sample.Density, sample.HeightMeters);
            }
        }
    }

    bool GrassField::BuildSkyOcclusionUndergrowth(Rendering::SkyOcclusionFieldLayout& outLayout,
        Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel>& outTexels,
        float texelMeters, uint32_t maxResolution) const
    {
        Rendering::SkyOcclusionFieldLayout layout{};
        if (!ComputeUndergrowthLayout(layout, texelMeters, maxResolution))
        {
            return false;
        }
        Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel> texels(
            static_cast<size_t>(layout.Width) * layout.Height);
        FillUndergrowth(layout, texels, {0, 0, layout.Width, layout.Height});
        outTexels.swap(texels);
        outLayout = layout;
        return true;
    }

    bool GrassField::UpdateSkyOcclusionUndergrowth(Container::Span<const GrassChunkCoord> changedChunks,
        Rendering::SkyOcclusionFieldLayout& inOutLayout,
        Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel>& inOutTexels,
        float texelMeters, uint32_t maxResolution) const
    {
        Rendering::SkyOcclusionFieldLayout layout{};
        if (!ComputeUndergrowthLayout(layout, texelMeters, maxResolution))
        {
            return false;
        }

        const size_t count = static_cast<size_t>(layout.Width) * layout.Height;
        // 配置は予約欄を含めて 32 バイトで、詰め物はない。
        if (std::memcmp(&layout, &inOutLayout, sizeof(layout)) != 0 || inOutTexels.size() != count)
        {
            inOutTexels.assign(count, {});
            FillUndergrowth(layout, inOutTexels, {0, 0, layout.Width, layout.Height});
            inOutLayout = layout;
            return true;
        }

        // 補間で隣の画素を読み、欠けていれば ReadPixel がさらに 1 画素先を探す。
        // 丸めの余裕を加えて粗い層の 3 画素分広げ、点の中心の番号も外側へ丸める。
        const double chunkSize = m_Desc.ChunkSizeMeters;
        const double margin = 3.0 * chunkSize / std::min(m_Desc.LayerAResolution, m_Desc.LayerBResolution);
        // Sample に渡す直前の float への丸めを見込む。最大値では有限な内側の 1 目盛りを使う。
        const auto floatSpacing = [](double position)
        {
            constexpr float maxFloat = std::numeric_limits<float>::max();
            const float edge = static_cast<float>(std::min(std::abs(position), static_cast<double>(maxFloat)));
            const float adjacent = std::nextafter(edge, edge == maxFloat ? 0.0f : maxFloat);
            return std::abs(static_cast<double>(adjacent) - edge);
        };
        const auto getRange = [&](int32_t coord, double origin, uint32_t limit, uint32_t& begin, uint32_t& end)
        {
            const double low = static_cast<double>(coord) * chunkSize - margin;
            const double high = (static_cast<double>(coord) + 1.0) * chunkSize + margin;
            const double first = std::floor((low - floatSpacing(low) - origin) / layout.TexelMeters - 0.5);
            const double last = std::ceil((high + floatSpacing(high) - origin) / layout.TexelMeters - 0.5);
            begin = static_cast<uint32_t>(std::clamp(first, 0.0, static_cast<double>(limit)));
            end = static_cast<uint32_t>(std::clamp(last + 1.0, 0.0, static_cast<double>(limit)));
        };

        Container::VariableArray<UndergrowthRect> rects;
        size_t pointCount = 0;
        for (const GrassChunkCoord coord : changedChunks)
        {
            UndergrowthRect rect;
            getRange(coord.X, layout.OriginX, layout.Width, rect.BeginX, rect.EndX);
            getRange(coord.Z, layout.OriginZ, layout.Height, rect.BeginZ, rect.EndZ);
            pointCount += static_cast<size_t>(rect.EndX - rect.BeginX) * (rect.EndZ - rect.BeginZ);
            if (pointCount >= count)
            {
                FillUndergrowth(layout, inOutTexels, {0, 0, layout.Width, layout.Height});
                return true;
            }
            rects.push_back(rect);
        }
        for (const UndergrowthRect& rect : rects)
        {
            FillUndergrowth(layout, inOutTexels, rect);
        }
        return true;
    }

    Container::TSharedPtr<const Rendering::GrassFieldRenderData> GrassField::BuildRenderData(
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> groundHeightField)
    {
        auto data = Container::MakeShared<Rendering::GrassFieldRenderData>();
        data->ChunkSizeMeters = m_Desc.ChunkSizeMeters;
        data->LayerAResolution = m_Desc.LayerAResolution;
        data->LayerBResolution = m_Desc.LayerBResolution;
        data->ContentRevision = m_Revision;
        data->FieldId = m_FieldId;
        data->SpeciesRevision = m_SpeciesRevision;
        data->GroundHeightField = std::move(groundHeightField);
        data->Chunks = m_RenderChunks;

        // 写しの構造体を複製しても、最後の複製が消えるまで同じ持ち主を追跡する。
        struct PixelOwner
        {
            Container::TSharedPtr<const PixelStorage> Storage;
        };
        PruneSnapshots();
        data->PixelOwner = Container::MakeShared<PixelOwner>(m_Pixels);
        m_Snapshots.push_back({++m_SnapshotSerial, data->PixelOwner});
        if (m_Pixels)
        {
            data->LayerAPixels = {m_Pixels->LayerA.data(), m_Pixels->LayerA.size()};
            data->LayerBPixels = {m_Pixels->LayerB.data(), m_Pixels->LayerB.size()};
        }

        data->Species.reserve(m_SpeciesTable.GetCount());
        for (const GrassSpecies& species : m_SpeciesTable.GetAll())
        {
            Rendering::GrassSpeciesGpuData gpu{};
            CopyColor(species.RootColor, gpu.RootColor);
            CopyColor(species.TipColor, gpu.TipColor);
            CopyColor(species.WetColor, gpu.WetColor);
            gpu.HeightMinMeters = species.HeightMinMeters;
            gpu.HeightMaxMeters = species.HeightMaxMeters;
            gpu.BladeWidthMeters = species.BladeWidthMeters;
            gpu.Bend = species.Bend;
            gpu.Stiffness = species.Stiffness;
            gpu.Roughness = species.Roughness;
            gpu.WetRoughness = species.WetRoughness;
            gpu.WetDroop = species.WetDroop;
            gpu.WindResponse = species.WindResponse;
            gpu.TrampleResponse = species.TrampleResponse;
            gpu.Opacity = species.Opacity;
            gpu.BladesPerSquareMeter = species.BladesPerSquareMeter;
            for (uint32_t index = 0; index < GrassLodPointCount; ++index)
            {
                gpu.LodDistanceMeters[index] = species.Lod[index].DistanceMeters;
                gpu.LodKeepFraction[index] = species.Lod[index].KeepFraction;
            }
            CopyColor(species.Dryness.Color, gpu.DryColor);
            gpu.DryColor[3] = species.Dryness.ColorWeight;
            gpu.DrynessScales[0] = species.Dryness.DensityScale;
            gpu.DrynessScales[1] = species.Dryness.HeightScale;
            gpu.DrynessScales[2] = species.Dryness.BendAdd;
            gpu.DrynessScales[3] = species.Dryness.FarColorWeight;
            gpu.DrynessFar[0] = species.Dryness.FarHeightFlatten;
            gpu.DrynessFar[1] = 0.0f;
            gpu.DrynessFar[2] = 0.0f;
            gpu.DrynessFar[3] = 0.0f;
            data->Species.push_back(gpu);
        }
        return data;
    }
} // namespace NorvesLib::Core::Vegetation
