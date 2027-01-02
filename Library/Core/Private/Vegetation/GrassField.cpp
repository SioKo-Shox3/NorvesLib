#include "Vegetation/GrassField.h"

#include "Container/Set.h"
#include "Rendering/GrassGenerateReference.h"
#include "Vegetation/DrynessMap.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    size_t GrassFieldChunkList::Leaf::LowerBound(int32_t x, int32_t z) const
    {
        const Entry* pFirst = Items.data();
        const Entry* pFound = std::lower_bound(pFirst, pFirst + Used, z, [x](const Entry& entry, int32_t row)
        {
            return entry.ChunkZ < row || (entry.ChunkZ == row && entry.ChunkX < x);
        });
        return static_cast<size_t>(pFound - pFirst);
    }

    size_t GrassFieldChunkList::Branch::FindChild(int32_t x, int32_t z) const
    {
        // 末尾を超える追加も最後の子に入れる。
        const NodePtr* pFirst = Items.data();
        const NodePtr* pFound = std::lower_bound(pFirst, pFirst + Used - 1, z, [x](const NodePtr& child, int32_t row)
        {
            return child->Range.MaxZ < row || (child->Range.MaxZ == row && child->LastX < x);
        });
        return static_cast<size_t>(pFound - pFirst);
    }

    void GrassFieldChunkList::Leaf::Refresh()
    {
        Count = Used;
        LastX = Items[Used - 1].ChunkX;
        Range = {Items[0].ChunkX, Items[0].ChunkZ, Items[0].ChunkX, Items[Used - 1].ChunkZ};
        for (size_t i = 1; i < Used; ++i)
        {
            Range.MinX = std::min(Range.MinX, Items[i].ChunkX);
            Range.MaxX = std::max(Range.MaxX, Items[i].ChunkX);
        }
    }

    void GrassFieldChunkList::Branch::Refresh()
    {
        Count = 0;
        LastX = Items[Used - 1]->LastX;
        Range = Items[0]->Range;
        Range.MaxZ = Items[Used - 1]->Range.MaxZ;
        for (size_t i = 0; i < Used; ++i)
        {
            const Node& child = *Items[i];
            Count += child.Count;
            PrefixCounts[i] = Count;
            Range.MinX = std::min(Range.MinX, child.Range.MinX);
            Range.MaxX = std::max(Range.MaxX, child.Range.MaxX);
        }
    }

    void GrassFieldChunkList::MakeWritable(NodePtr& node)
    {
        if (node.use_count() == 1)
        {
            // 別スレッドが写しを手放す前の読み取りを、この節への書き込みより先に完了させる。
            std::atomic_thread_fence(std::memory_order_acquire);
            return;
        }

        // 親を先に複製すると、子の共有数にも古い親と新しい親の両方が反映される。
        if (node->bIsLeaf)
        {
            node = Container::MakeShared<Leaf>(static_cast<const Leaf&>(*node));
        }
        else
        {
            node = Container::MakeShared<Branch>(static_cast<const Branch&>(*node));
        }
    }

    template<typename TNode, typename TItem>
    GrassFieldChunkList::NodePtr GrassFieldChunkList::Insert(TNode& node, size_t index, TItem item)
    {
        Container::TSharedPtr<TNode> right;
        TNode* pTarget = &node;
        if (node.Used == node.Items.size())
        {
            right = Container::MakeShared<TNode>();
            const size_t middle = node.Used / 2;
            std::move(node.Items.begin() + middle, node.Items.end(), right->Items.begin());
            right->Used = node.Used - middle;
            node.Used = middle;
            if (index >= middle)
            {
                pTarget = right.get();
                index -= middle;
            }
        }

        auto* pItems = pTarget->Items.data();
        std::move_backward(pItems + index, pItems + pTarget->Used, pItems + pTarget->Used + 1);
        pItems[index] = std::move(item);
        ++pTarget->Used;
        node.Refresh();
        if (right)
        {
            right->Refresh();
        }
        return right;
    }

    GrassFieldChunkList::NodePtr GrassFieldChunkList::SetInNode(NodePtr& node, const Entry& entry)
    {
        MakeWritable(node);
        if (node->bIsLeaf)
        {
            auto& leaf = static_cast<Leaf&>(*node);
            const size_t index = leaf.LowerBound(entry.ChunkX, entry.ChunkZ);
            if (index < leaf.Used && leaf.Items[index].ChunkX == entry.ChunkX && leaf.Items[index].ChunkZ == entry.ChunkZ)
            {
                leaf.Items[index] = entry;
                return nullptr;
            }
            return Insert(leaf, index, entry);
        }

        auto& branch = static_cast<Branch&>(*node);
        const size_t index = branch.FindChild(entry.ChunkX, entry.ChunkZ);
        NodePtr right = SetInNode(branch.Items[index], entry);
        if (right)
        {
            return Insert(branch, index + 1, std::move(right));
        }
        branch.Refresh();
        return nullptr;
    }

    void GrassFieldChunkList::Set(const GrassFieldChunkRenderData& entry)
    {
        if (!m_Root)
        {
            m_Root = Container::MakeShared<Leaf>();
        }
        NodePtr right = SetInNode(m_Root, entry);
        if (right)
        {
            auto root = Container::MakeShared<Branch>();
            root->Items[0] = std::move(m_Root);
            root->Items[1] = std::move(right);
            root->Used = 2;
            root->Refresh();
            m_Root = std::move(root);
        }
    }

    void GrassFieldChunkList::EraseFromNode(NodePtr& node, int32_t x, int32_t z)
    {
        MakeWritable(node);
        if (node->bIsLeaf)
        {
            auto& leaf = static_cast<Leaf&>(*node);
            Entry* pItem = leaf.Items.data() + leaf.LowerBound(x, z);
            std::move(pItem + 1, leaf.Items.data() + leaf.Used, pItem);
            if (--leaf.Used > 0)
            {
                leaf.Refresh();
            }
            return;
        }

        auto& branch = static_cast<Branch&>(*node);
        const size_t index = branch.FindChild(x, z);
        EraseFromNode(branch.Items[index], x, z);
        if (branch.Items[index]->Used == 0)
        {
            NodePtr* pChild = branch.Items.data() + index;
            std::move(pChild + 1, branch.Items.data() + branch.Used, pChild);
            branch.Items[--branch.Used].reset();
        }
        if (branch.Used > 0)
        {
            branch.Refresh();
        }
    }

    bool GrassFieldChunkList::Erase(int32_t chunkX, int32_t chunkZ)
    {
        if (!m_Root)
        {
            return false;
        }

        // 存在しない座標のために共有中の節を複製しない。
        const Node* pNode = m_Root.get();
        while (!pNode->bIsLeaf)
        {
            const auto& branch = static_cast<const Branch&>(*pNode);
            pNode = branch.Items[branch.FindChild(chunkX, chunkZ)].get();
        }
        const auto& leaf = static_cast<const Leaf&>(*pNode);
        const size_t index = leaf.LowerBound(chunkX, chunkZ);
        if (index == leaf.Used || leaf.Items[index].ChunkX != chunkX || leaf.Items[index].ChunkZ != chunkZ)
        {
            return false;
        }

        EraseFromNode(m_Root, chunkX, chunkZ);
        if (m_Root->Used == 0)
        {
            m_Root.reset();
        }
        else
        {
            while (!m_Root->bIsLeaf && m_Root->Used == 1)
            {
                NodePtr child = static_cast<const Branch&>(*m_Root).Items[0];
                m_Root = std::move(child);
            }
        }
        return true;
    }
} // 名前空間 NorvesLib::Core::Rendering

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        std::atomic<uint64_t> g_NextFieldId{1};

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

        using UndergrowthTexels = Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel>;

        bool CanReuseUndergrowth(const Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer>& previous,
            uint64_t fieldId, const Rendering::SkyOcclusionFieldLayout& layout)
        {
            // 配置は予約欄を含めて 32 バイトで、詰め物はない。
            return previous && previous->FieldId == fieldId &&
                std::memcmp(&previous->Layout, &layout, sizeof(layout)) == 0 &&
                Rendering::IsValidSkyOcclusionUndergrowthLayer(*previous);
        }

        bool AreEqualUndergrowthTexels(const UndergrowthTexels& lhs, const UndergrowthTexels& rhs)
        {
            return lhs.size() == rhs.size() &&
                std::memcmp(lhs.data(), rhs.data(), lhs.size() * sizeof(Rendering::SkyOcclusionUndergrowthTexel)) == 0;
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

    GrassField::GrassField(const GrassField& other)
        : m_Desc(other.m_Desc)
        , m_Chunks(other.m_Chunks)
        , m_RenderChunks(other.m_RenderChunks)
        , m_Pixels(other.m_Pixels ? Container::MakeShared<PixelStorage>(*other.m_Pixels) : nullptr)
        , m_PixelOwner(m_Pixels ? Container::MakeShared<PixelOwner>(m_Pixels) : nullptr)
        , m_FreeSlots(other.m_FreeSlots)
        , m_SpeciesTable(other.m_SpeciesTable)
        , m_DefaultGround(other.m_DefaultGround)
        , m_pGroundHeightSource(other.m_pGroundHeightSource)
        , m_FieldId(g_NextFieldId.fetch_add(1, std::memory_order_relaxed))
        , m_Revision(other.m_Revision)
        , m_SpeciesRevision(other.m_SpeciesRevision)
        , m_ChunkHistory(other.m_ChunkHistory)
        , m_OldestCollectableRevision(other.m_OldestCollectableRevision)
    {
        // 元の写しからは新しい領域が見えないので、区画の使用履歴は引き継がない。
        for (auto& [key, chunk] : m_Chunks)
        {
            chunk.WrittenAt = 0;
        }
        for (const RetiredSlot& retired : other.m_RetiredSlots)
        {
            m_FreeSlots.push_back(retired.Slot);
        }
    }

    GrassField& GrassField::operator=(const GrassField& other)
    {
        if (this != &other)
        {
            GrassField copy(other);
            Swap(copy);
        }
        return *this;
    }

    GrassField::GrassField(GrassField&& other) noexcept
        : GrassField(other.m_Desc)
    {
        Swap(other);
    }

    GrassField& GrassField::operator=(GrassField&& other) noexcept
    {
        if (this != &other)
        {
            GrassField moved(std::move(other));
            Swap(moved);
        }
        return *this;
    }

    void GrassField::Swap(GrassField& other) noexcept
    {
        std::swap(m_Desc, other.m_Desc);
        m_Chunks.swap(other.m_Chunks);
        std::swap(m_RenderChunks, other.m_RenderChunks);
        m_Pixels.swap(other.m_Pixels);
        m_PixelOwner.swap(other.m_PixelOwner);
        m_FreeSlots.swap(other.m_FreeSlots);
        m_RetiredSlots.swap(other.m_RetiredSlots);
        m_Snapshots.swap(other.m_Snapshots);
        std::swap(m_SnapshotSerial, other.m_SnapshotSerial);
        std::swap(m_SpeciesTable, other.m_SpeciesTable);
        std::swap(m_DefaultGround, other.m_DefaultGround);
        std::swap(m_pGroundHeightSource, other.m_pGroundHeightSource);
        std::swap(m_FieldId, other.m_FieldId);
        std::swap(m_Revision, other.m_Revision);
        std::swap(m_SpeciesRevision, other.m_SpeciesRevision);
        m_ChunkHistory.swap(other.m_ChunkHistory);
        std::swap(m_OldestCollectableRevision, other.m_OldestCollectableRevision);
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

    void GrassField::PreparePixelUpdate()
    {
        if (!m_PixelOwner)
        {
            return;
        }
        if (m_PixelOwner.use_count() == 1)
        {
            // 別スレッドが最後の写しを手放す前の読み取りを、区画への上書きより先に完了させる。
            std::atomic_thread_fence(std::memory_order_acquire);
            return;
        }

        auto nextOwner = Container::MakeShared<PixelOwner>(m_Pixels);
        m_Snapshots.push_back({++m_SnapshotSerial, m_PixelOwner});
        m_PixelOwner = std::move(nextOwner);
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

    void GrassField::RebuildStorage(uint32_t chunkCount, const Container::UnorderedMap<uint64_t, PendingChunk>& pending)
    {
        const uint32_t bytesA = LayerBytes(m_Desc.LayerAResolution);
        const uint32_t bytesB = LayerBytes(m_Desc.LayerBResolution);
        const uint32_t maxSlots = UINT32_MAX / std::max(bytesA, bytesB);
        const uint32_t spare = m_Pixels ? std::max(m_Desc.SpareChunkSlots, chunkCount / 2) : m_Desc.SpareChunkSlots;
        const uint32_t capacity = chunkCount + std::min(spare, maxSlots - chunkCount);
        auto pixels = Container::MakeShared<PixelStorage>();
        auto owner = Container::MakeShared<PixelOwner>(pixels);
        pixels->LayerA.resize(capacity * bytesA);
        pixels->LayerB.resize(capacity * bytesB);

        Rendering::GrassFieldChunkList chunks;
        uint32_t slot = 0;
        for (auto& [key, chunk] : m_Chunks)
        {
            const auto it = pending.find(key);
            // 除去済みの座標は m_Chunks にない。差し替える区画はこの後で新しい画素を書き込む。
            if (it == pending.end() || !it->second.Pixels)
            {
                std::memcpy(pixels->LayerA.data() + slot * bytesA,
                            m_Pixels->LayerA.data() + chunk.Slot * bytesA, bytesA);
                std::memcpy(pixels->LayerB.data() + slot * bytesB,
                            m_Pixels->LayerB.data() + chunk.Slot * bytesB, bytesB);
                chunks.Set({chunk.Coord.X, chunk.Coord.Z, slot * bytesA, slot * bytesB, chunk.ContentRevision});
            }
            chunk.Slot = slot++;
            chunk.WrittenAt = m_SnapshotSerial;
        }
        m_RenderChunks = std::move(chunks);
        m_Pixels = std::move(pixels);
        m_PixelOwner = std::move(owner);
        m_Snapshots.clear();
        m_RetiredSlots.clear();
        m_FreeSlots.clear();
        m_FreeSlots.reserve(capacity);
        for (uint32_t i = capacity; i > m_Chunks.size(); --i)
        {
            m_FreeSlots.push_back(i - 1);
        }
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

        // 除去する区画の RetiredAt に、直前までの写しの番号も含める。
        PreparePixelUpdate();
        ++m_Revision;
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
                m_ChunkHistory.push_back({chunk.Coord, m_Revision});
                m_RenderChunks.Erase(chunk.Coord.X, chunk.Coord.Z);
                m_Chunks.erase(it);
            }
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
                    m_ChunkHistory.push_back({chunk.Coord, m_Revision});
                    m_RenderChunks.Set({chunk.Coord.X, chunk.Coord.Z, chunk.Slot * layerABytes,
                                        chunk.Slot * layerBBytes, chunk.ContentRevision});
                }
                entry.Pixels = nullptr;
                continue;
            }
            if (IsSlotVisible(chunk))
            {
                ++needed;
            }
        }
        if (needed > m_FreeSlots.size())
        {
            RebuildStorage(static_cast<uint32_t>(chunkCount), pending);
        }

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
            m_ChunkHistory.push_back({chunk.Coord, m_Revision});
            chunk.WrittenAt = m_SnapshotSerial;
            const uint32_t offsetA = chunk.Slot * layerABytes;
            const uint32_t offsetB = chunk.Slot * layerBBytes;
            std::memcpy(m_Pixels->LayerA.data() + offsetA, update.LayerA.data(), layerABytes);
            // LayerB の A は基礎の枯れ度（cook が地形の枯れ草を写す）なのでそのまま保つ。
            std::memcpy(m_Pixels->LayerB.data() + offsetB, update.LayerB.data(), layerBBytes);
            m_RenderChunks.Set({chunk.Coord.X, chunk.Coord.Z, offsetA, offsetB, chunk.ContentRevision});
        }

        // 大量に除去すると上限も下がる。版の途中で切っても、その版より後の記録はすべて残る。
        const size_t historyLimit = 2 * std::max<size_t>(m_Chunks.size(), 64);
        while (m_ChunkHistory.size() > historyLimit)
        {
            const size_t discardCount = m_ChunkHistory.size() / 2;
            m_OldestCollectableRevision = m_ChunkHistory[discardCount - 1].Revision;
            m_ChunkHistory.erase(m_ChunkHistory.begin(), m_ChunkHistory.begin() + discardCount);
        }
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

    bool GrassField::GetChunkPixels(GrassChunkCoord coord, Container::Span<const uint8_t>& outLayerA,
                                    Container::Span<const uint8_t>& outLayerB) const
    {
        const Chunk* pChunk = FindChunk(coord);
        if (!pChunk)
        {
            return false;
        }
        const uint32_t bytesA = LayerBytes(m_Desc.LayerAResolution);
        const uint32_t bytesB = LayerBytes(m_Desc.LayerBResolution);
        outLayerA = {m_Pixels->LayerA.data() + pChunk->Slot * bytesA, bytesA};
        outLayerB = {m_Pixels->LayerB.data() + pChunk->Slot * bytesB, bytesB};
        return true;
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

    uint64_t GrassField::GetSpeciesRevision() const
    {
        return m_SpeciesRevision;
    }

    uint64_t GrassField::GetFieldId() const
    {
        return m_FieldId;
    }

    uint64_t GrassField::GetChunkRevision(GrassChunkCoord coord) const
    {
        const Chunk* chunk = FindChunk(coord);
        return chunk ? chunk->ContentRevision : 0;
    }

    bool GrassField::CollectChangedChunks(uint64_t sinceRevision, Container::VariableArray<GrassChunkCoord>& outChunks) const
    {
        outChunks.clear();
        if (sinceRevision < m_OldestCollectableRevision || sinceRevision > m_Revision)
        {
            return false;
        }

        Container::UnorderedSet<uint64_t> seen;
        for (auto it = m_ChunkHistory.rbegin(); it != m_ChunkHistory.rend() && it->Revision > sinceRevision; ++it)
        {
            if (seen.insert(MakeChunkKey(it->Coord)).second)
            {
                outChunks.push_back(it->Coord);
            }
        }
        return true;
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
        Rendering::GrassFieldChunkList::Bounds bounds;
        if (!m_RenderChunks.GetBounds(bounds) || !std::isfinite(m_Desc.ChunkSizeMeters) || m_Desc.ChunkSizeMeters <= 0.0f ||
            !std::isfinite(texelMeters) || texelMeters <= 0.0f || maxResolution == 0u)
        {
            return false;
        }

        const double minX = static_cast<double>(bounds.MinX) * m_Desc.ChunkSizeMeters;
        const double minZ = static_cast<double>(bounds.MinZ) * m_Desc.ChunkSizeMeters;
        const double maxX = static_cast<double>(static_cast<int64_t>(bounds.MaxX) + 1) * m_Desc.ChunkSizeMeters;
        const double maxZ = static_cast<double>(static_cast<int64_t>(bounds.MaxZ) + 1) * m_Desc.ChunkSizeMeters;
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
        Container::Span<Rendering::SkyOcclusionUndergrowthTexel> texels,
        Rendering::SkyOcclusionUndergrowthTileRect tile, UndergrowthRect rect) const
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
                texels[static_cast<size_t>(j - tile.BeginZ) * tile.Width + (i - tile.BeginX)] =
                    Rendering::ComputeSkyOcclusionUndergrowthLayer(sample.Density, sample.HeightMeters);
            }
        }
    }

    Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> GrassField::BuildSkyOcclusionUndergrowth(
        const Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer>& previous,
        float texelMeters, uint32_t maxResolution) const
    {
        Rendering::SkyOcclusionFieldLayout layout{};
        if (!ComputeUndergrowthLayout(layout, texelMeters, maxResolution))
        {
            return nullptr;
        }

        const bool bCanReuse = CanReuseUndergrowth(previous, m_FieldId, layout);
        const auto grid = Rendering::GetSkyOcclusionUndergrowthTileGrid(layout);
        const size_t count = static_cast<size_t>(grid.Columns) * grid.Rows;
        auto layer = Container::MakeShared<Rendering::SkyOcclusionUndergrowthLayer>();
        layer->FieldId = m_FieldId;
        layer->Layout = layout;
        layer->Tiles.reserve(count);
        bool bChanged = false;
        for (size_t index = 0; index < count; ++index)
        {
            const auto tile = Rendering::GetSkyOcclusionUndergrowthTileRect(layout, index);
            auto texels = Container::MakeShared<UndergrowthTexels>(static_cast<size_t>(tile.Width) * tile.Height);
            FillUndergrowth(layout, *texels, tile,
                {tile.BeginX, tile.BeginZ, tile.BeginX + tile.Width, tile.BeginZ + tile.Height});
            if (bCanReuse && AreEqualUndergrowthTexels(*texels, *previous->Tiles[index].Texels))
            {
                layer->Tiles.push_back(previous->Tiles[index]);
            }
            else
            {
                layer->Tiles.push_back({std::move(texels), m_Revision});
                bChanged = true;
            }
        }
        return bChanged ? layer : previous;
    }

    Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> GrassField::UpdateSkyOcclusionUndergrowth(
        const Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer>& previous,
        Container::Span<const GrassChunkCoord> changedChunks, float texelMeters, uint32_t maxResolution) const
    {
        Rendering::SkyOcclusionFieldLayout layout{};
        if (!ComputeUndergrowthLayout(layout, texelMeters, maxResolution))
        {
            return nullptr;
        }
        if (!CanReuseUndergrowth(previous, m_FieldId, layout))
        {
            return BuildSkyOcclusionUndergrowth(previous, texelMeters, maxResolution);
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
        rects.reserve(changedChunks.size());
        for (const GrassChunkCoord coord : changedChunks)
        {
            UndergrowthRect rect;
            getRange(coord.X, layout.OriginX, layout.Width, rect.BeginX, rect.EndX);
            getRange(coord.Z, layout.OriginZ, layout.Height, rect.BeginZ, rect.EndZ);
            if (rect.BeginX < rect.EndX && rect.BeginZ < rect.EndZ)
            {
                rects.push_back(rect);
            }
        }

        if (rects.empty())
        {
            return previous;
        }

        // 掃引でまとめた矩形を区画の境界で切る。同じ区画に別の帯が掛かっても複製は最初の一度だけ。
        const auto grid = Rendering::GetSkyOcclusionUndergrowthTileGrid(layout);
        Container::VariableArray<Container::TSharedPtr<UndergrowthTexels>> writable(previous->Tiles.size());
        const auto fillRect = [&](UndergrowthRect rect)
        {
            constexpr uint32_t side = Rendering::SkyOcclusionUndergrowthTileTexels;
            for (uint32_t row = rect.BeginZ / side; row <= (rect.EndZ - 1u) / side; ++row)
            {
                for (uint32_t column = rect.BeginX / side; column <= (rect.EndX - 1u) / side; ++column)
                {
                    const size_t index = static_cast<size_t>(row) * grid.Columns + column;
                    const auto tile = Rendering::GetSkyOcclusionUndergrowthTileRect(layout, index);
                    auto& texels = writable[index];
                    if (!texels)
                    {
                        texels = Container::MakeShared<UndergrowthTexels>(*previous->Tiles[index].Texels);
                    }
                    FillUndergrowth(layout, *texels, tile, {
                        std::max(rect.BeginX, tile.BeginX), std::max(rect.BeginZ, tile.BeginZ),
                        std::min(rect.EndX, tile.BeginX + tile.Width), std::min(rect.EndZ, tile.BeginZ + tile.Height)});
                }
            }
        };

        // 矩形の番号順が X の開始順になるように、最初に一度だけ並べる。
        std::sort(rects.begin(), rects.end(), [](const UndergrowthRect& left, const UndergrowthRect& right)
        {
            return left.BeginX < right.BeginX;
        });
        struct Boundary
        {
            uint32_t Z;
            size_t RectIndex;
        };
        Container::VariableArray<Boundary> boundaries;
        boundaries.reserve(2 * rects.size());
        for (size_t i = 0; i < rects.size(); ++i)
        {
            boundaries.push_back({rects[i].BeginZ, i});
            boundaries.push_back({rects[i].EndZ, i});
        }
        std::sort(boundaries.begin(), boundaries.end(), [](const Boundary& left, const Boundary& right)
        {
            return left.Z < right.Z;
        });

        // 同じ Z で始まる矩形と終わる矩形をまとめて反映し、次の帯に掛かるものだけを残す。
        Container::Set<size_t> active;
        size_t next = 0;
        while (next < boundaries.size())
        {
            const uint32_t beginZ = boundaries[next].Z;
            while (next < boundaries.size() && boundaries[next].Z == beginZ)
            {
                const size_t index = boundaries[next++].RectIndex;
                if (rects[index].BeginZ == beginZ)
                {
                    active.insert(index);
                }
                else
                {
                    active.erase(index);
                }
            }
            if (next == boundaries.size() || active.empty())
            {
                continue;
            }

            const uint32_t endZ = boundaries[next].Z;
            auto it = active.begin();
            const UndergrowthRect& first = rects[*it];
            UndergrowthRect merged{first.BeginX, beginZ, first.EndX, endZ};
            for (++it; it != active.end(); ++it)
            {
                const UndergrowthRect& rect = rects[*it];
                if (rect.BeginX <= merged.EndX)
                {
                    merged.EndX = std::max(merged.EndX, rect.EndX);
                }
                else
                {
                    fillRect(merged);
                    merged = {rect.BeginX, beginZ, rect.EndX, endZ};
                }
            }
            fillRect(merged);
        }

        // すべての帯を書き終えてから比べ、値が変わった区画があれば一覧を一度だけ複製する。
        Container::TSharedPtr<Rendering::SkyOcclusionUndergrowthLayer> layer;
        for (size_t index = 0; index < writable.size(); ++index)
        {
            auto& texels = writable[index];
            if (!texels || AreEqualUndergrowthTexels(*texels, *previous->Tiles[index].Texels))
            {
                continue;
            }
            if (!layer)
            {
                layer = Container::MakeShared<Rendering::SkyOcclusionUndergrowthLayer>(*previous);
            }
            layer->Tiles[index] = {std::move(texels), m_Revision};
        }
        return layer ? layer : previous;
    }

    Container::TSharedPtr<const Rendering::GrassFieldRenderData> GrassField::BuildRenderData() const
    {
        return BuildRenderDataWithGround(nullptr);
    }

    Container::TSharedPtr<const Rendering::GrassFieldRenderData> GrassField::BuildRenderDataWithGround(
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> groundHeightField,
        Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> undergrowth) const
    {
        auto data = Container::MakeShared<Rendering::GrassFieldRenderData>();
        data->ChunkSizeMeters = m_Desc.ChunkSizeMeters;
        data->LayerAResolution = m_Desc.LayerAResolution;
        data->LayerBResolution = m_Desc.LayerBResolution;
        data->ContentRevision = m_Revision;
        data->FieldId = m_FieldId;
        data->SpeciesRevision = m_SpeciesRevision;
        data->GroundHeightField = std::move(groundHeightField);
        data->Undergrowth = std::move(undergrowth);
        data->Chunks = m_RenderChunks;
        data->PixelOwner = m_PixelOwner;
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
