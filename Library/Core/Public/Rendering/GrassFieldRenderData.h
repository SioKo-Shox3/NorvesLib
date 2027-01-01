#pragma once

#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace NorvesLib::Core::Rendering
{
    namespace Terrain
    {
        class TerrainHeightField;
    }

    /** @brief 種別の GPU 向けデータ（16 バイト境界の並びで std430 の配列に使用） */
    struct GrassSpeciesGpuData
    {
        /** @brief 根元の色（線形 RGB、A は未使用の 0） */
        float RootColor[4];
        /** @brief 草先の色（線形 RGB、A は未使用の 0） */
        float TipColor[4];
        /** @brief 湿ったときの色（線形 RGB、A は未使用の 0） */
        float WetColor[4];
        /** @brief 草丈の最小値（m） */
        float HeightMinMeters;
        /** @brief 草丈の最大値（m） */
        float HeightMaxMeters;
        /** @brief 葉の幅（m） */
        float BladeWidthMeters;
        /** @brief 曲がり具合 */
        float Bend;
        /** @brief 硬さ */
        float Stiffness;
        /** @brief 通常時の粗さ */
        float Roughness;
        /** @brief 湿ったときの粗さ */
        float WetRoughness;
        /** @brief 湿ったときの垂れ具合 */
        float WetDroop;
        /** @brief 風への応答 */
        float WindResponse;
        /** @brief 踏みつけへの応答 */
        float TrampleResponse;
        /** @brief 不透明度 */
        float Opacity;
        /** @brief 1 平方メートルあたりの葉の枚数 */
        float BladesPerSquareMeter;
        /** @brief LOD の距離（m） */
        float LodDistanceMeters[4];
        /** @brief LOD ごとに残す割合 */
        float LodKeepFraction[4];
        /** @brief 枯れた色（線形 RGB）と、A に近景で寄せる重み */
        float DryColor[4];
        /** @brief 枯れ度 1 での密度の倍率、高さの倍率、曲がりの増し、遠景で色を寄せる重み */
        float DrynessScales[4];
        /** @brief 遠景で草丈を潰す重み、yzw は予約の 0 */
        float DrynessFar[4];
    };
    static_assert(sizeof(GrassSpeciesGpuData) % 16 == 0);
    static_assert(sizeof(GrassSpeciesGpuData) == 176);

    /** @brief 草の場の 1 チャンクの描画データ */
    struct GrassFieldChunkRenderData
    {
        /** @brief チャンクの X 座標 */
        int32_t ChunkX = 0;
        /** @brief チャンクの Z 座標 */
        int32_t ChunkZ = 0;
        /** @brief LayerAPixels 内の先頭バイト位置（RGBA8、行は +X、列は +Z） */
        uint32_t LayerAByteOffset = 0;
        /** @brief LayerBPixels 内の先頭バイト位置 */
        uint32_t LayerBByteOffset = 0;
        /** @brief このチャンクの画素が最後に変わったときの場の版 */
        uint64_t ContentRevision = 0;
    };

    /**
     * @brief (ChunkZ, ChunkX) の昇順でチャンクを保持し、コピー間で木の節を共有する。
     * 描画用の写しかそのコピーが残っている間、葉の項目の番地と値は変わらない。
     */
    class GrassFieldChunkList
    {
    public:
        /** @brief 全チャンクを含む座標の範囲。両端を含む。 */
        struct Bounds
        {
            int32_t MinX;
            int32_t MinZ;
            int32_t MaxX;
            int32_t MaxZ;
        };

    private:
        using Entry = GrassFieldChunkRenderData;

        struct Node
        {
            explicit Node(bool bLeaf) : bIsLeaf(bLeaf)
            {
            }

            bool bIsLeaf;
            size_t Used = 0;
            size_t Count = 0;
            Bounds Range{};
            // 辞書順の末尾は (MaxZ, LastX)。MaxX は別の行にある場合がある。
            int32_t LastX = 0;
        };

        using NodePtr = Container::TSharedPtr<Node>;

        struct Leaf : Node
        {
            Leaf() : Node(true)
            {
            }

            Container::FixedArray<Entry, 64> Items;

            size_t LowerBound(int32_t x, int32_t z) const;
            void Refresh();
        };

        struct Branch : Node
        {
            Branch() : Node(false), PrefixCounts(size_t{0})
            {
            }

            Container::FixedArray<NodePtr, 32> Items;
            Container::FixedArray<size_t, 32> PrefixCounts;

            size_t FindChild(int32_t x, int32_t z) const;
            void Refresh();
        };

        NodePtr m_Root;

        static const Leaf* FindLeaf(const Node* pNode, size_t& index)
        {
            while (!pNode->bIsLeaf)
            {
                const auto& branch = static_cast<const Branch&>(*pNode);
                const size_t* pCounts = branch.PrefixCounts.data();
                size_t first = 0;
                size_t last = branch.Used - 1;
                while (first < last)
                {
                    const size_t middle = (first + last) / 2;
                    if (index < pCounts[middle])
                    {
                        last = middle;
                    }
                    else
                    {
                        first = middle + 1;
                    }
                }
                if (first != 0)
                {
                    index -= pCounts[first - 1];
                }
                pNode = branch.Items.data()[first].get();
            }
            return static_cast<const Leaf*>(pNode);
        }

        static void MakeWritable(NodePtr& node);
        template<typename TNode, typename TItem>
        static NodePtr Insert(TNode& node, size_t index, TItem item);
        static NodePtr SetInNode(NodePtr& node, const Entry& entry);
        static void EraseFromNode(NodePtr& node, int32_t x, int32_t z);

    public:
        /** @brief 葉の中を番地順に進み、葉を移るときだけ木を引く反復子。 */
        class const_iterator
        {
        public:
            using iterator_category = std::forward_iterator_tag;
            using value_type = GrassFieldChunkRenderData;
            using difference_type = std::ptrdiff_t;
            using pointer = const value_type*;
            using reference = const value_type&;

            /** @brief 終端を作る。 */
            const_iterator() = default;

            /** @brief 現在の項目を返す。 */
            reference operator*() const
            {
                return *m_pCurrent;
            }

            /** @brief 現在の項目の番地を返す。 */
            pointer operator->() const
            {
                return m_pCurrent;
            }

            /** @brief 次の項目へ進む。 */
            const_iterator& operator++()
            {
                if (++m_pCurrent == m_pLeafEnd)
                {
                    AdvanceLeaf();
                }
                return *this;
            }

            /** @brief 次の項目へ進み、進む前の位置を返す。 */
            const_iterator operator++(int)
            {
                const_iterator previous = *this;
                ++*this;
                return previous;
            }

            /** @brief 同じ項目か、どちらも終端なら true を返す。 */
            bool operator==(const const_iterator& other) const
            {
                return m_pCurrent == other.m_pCurrent;
            }

        private:
            friend class GrassFieldChunkList;

            explicit const_iterator(const Node* pRoot) : m_pRoot(pRoot)
            {
                AdvanceLeaf();
            }

            void AdvanceLeaf()
            {
                if (!m_pRoot || m_NextIndex == m_pRoot->Count)
                {
                    m_pCurrent = nullptr;
                    return;
                }
                size_t index = m_NextIndex;
                const Leaf* pLeaf = FindLeaf(m_pRoot, index);
                m_pCurrent = pLeaf->Items.data();
                m_pLeafEnd = m_pCurrent + pLeaf->Used;
                m_NextIndex += pLeaf->Used;
            }

            const Node* m_pRoot = nullptr;
            pointer m_pCurrent = nullptr;
            pointer m_pLeafEnd = nullptr;
            size_t m_NextIndex = 0;
        };

        /** @brief チャンクの件数を返す。 */
        size_t size() const
        {
            return m_Root ? m_Root->Count : 0;
        }

        /** @brief チャンクがなければ true を返す。 */
        bool empty() const
        {
            return !m_Root;
        }

        /** @brief 昇順で指定した位置の項目を返す。 */
        const Entry& operator[](size_t index) const
        {
            const Leaf* pLeaf = FindLeaf(m_Root.get(), index);
            return pLeaf->Items.data()[index];
        }

        /** @brief 先頭の反復子を返す。 */
        const_iterator begin() const
        {
            return const_iterator(m_Root.get());
        }

        /** @brief 終端の反復子を返す。 */
        const_iterator end() const
        {
            return {};
        }

        /** @brief 同一性の確認用に先頭の番地を返す。空なら nullptr。葉をまたぐ項目は連続しない。 */
        const Entry* data() const
        {
            return empty() ? nullptr : &(*this)[0];
        }

        /** @brief 全チャンクを覆う範囲を返す。空なら false を返し、出力は変更しない。 */
        bool GetBounds(Bounds& outBounds) const
        {
            if (empty())
            {
                return false;
            }
            outBounds = m_Root->Range;
            return true;
        }

        /** @brief 同じ座標の項目を差し替え、なければ昇順を保って追加する。 */
        void Set(const GrassFieldChunkRenderData& entry);

        /** @brief 指定した座標の項目を取り除く。見つからなければ false を返す。 */
        bool Erase(int32_t chunkX, int32_t chunkZ);
    };

    /**
     * @brief 草の場と画素の領域を共有する描画用の写し。
     * Chunks が指す区画だけが有効で、写しとその複製がすべて消えるまで書き換わらない。
     */
    struct GrassFieldRenderData
    {
        /** @brief チャンクの大きさ（m） */
        float ChunkSizeMeters = 32.0f;
        /** @brief LayerA の解像度 */
        uint32_t LayerAResolution = 64;
        /** @brief LayerB の解像度 */
        uint32_t LayerBResolution = 32;
        /** @brief 場全体の版。画素が同じ更新でも進む。 */
        uint64_t ContentRevision = 0;
        /** @brief 写しを作り直しても変わらない場の番号。0 は場なし。 */
        uint64_t FieldId = 0;
        /** @brief 種の表を最後に設定したときの場の版 */
        uint64_t SpeciesRevision = 0;
        /** @brief チャンクの一覧（ChunkZ、ChunkX の昇順） */
        GrassFieldChunkList Chunks;
        /** @brief 両層の領域を保持し、複製どうしで区画の寿命を共有する。 */
        Container::TSharedPtr<const void> PixelOwner;
        /** @brief LayerA の共有領域全体。各区画は LayerAByteOffset から読む。
         * RGBA8（R: 密度、G: 高さ係数、B: 湿りの偏り［128 が中立］、A: 種別 ID 0..63） */
        Container::Span<const uint8_t> LayerAPixels;
        /** @brief LayerB の共有領域全体。各区画は LayerBByteOffset から読む。
         * RGBA8（RGB: 色味［128 が中立］、A: 基礎の枯れ度（0 = 生、255 = 枯れ）） */
        Container::Span<const uint8_t> LayerBPixels;
        /** @brief 種別の一覧（添字が種別 ID） */
        Container::VariableArray<GrassSpeciesGpuData> Species;
        /** @brief 草の根元を置く地形の高さ場。null なら生成設定の GroundHeightMeters の平面に置く。
         * 共有した高さ場は書き換えず、複数のスレッドから参照できる。 */
        Container::TSharedPtr<const Terrain::TerrainHeightField> GroundHeightField;
    };
} // namespace NorvesLib::Core::Rendering
