#pragma once

// ジオメトリのページの読み込み元の窓口。メッシュ 1 つにつき 1 つ持ち、ページの中身（頂点・インデックス・任意の拡張頂点）を範囲読みする。
// 読み込みは呼び出し側のスレッドを待たせない。本番はジョブシステムの範囲読み（CookedMeshPageSource）、テストでは偽物。

#include "Container/Containers.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering::MegaGeometry
{
    using namespace NorvesLib::Core::Container;

    /** @brief ページ 1 つの読み込みの結果 */
    struct GeometryPageReadResult
    {
        uint32_t PageId = 0;
        bool bSucceeded = false;
        /**
         * @brief ページの中身（失敗のときは空）
         *
         * 頂点（Mesh3DVertex と同じ並びの 32 バイト × ページの頂点数）に、クラスタのインデックス（uint32 ×
         * ページのインデックス数。クラスタの頂点の範囲の先頭からの相対）が続く。ページに拡張頂点があるときだけ、
         * インデックスの直後に頂点と同じ順で MeshVertexExtra（16 バイト × ページの頂点数）が続く。各配列の間に隙間はない。
         */
        VariableArray<uint8_t> Data;
    };

    /**
     * @brief ページの中身の読み込みの窓口（メッシュ 1 つに 1 つ）
     *
     * BeginRead はジョブを積むだけで待たない。ジョブは窓口より長く生きてもよい（結果の置き場は共有）。
     */
    class IGeometryPageSource
    {
    public:
        virtual ~IGeometryPageSource() = default;

        /** @brief ページの読み込みを始める。始められなければ false（ジョブを積めない・ページの番号が範囲外など） */
        virtual bool BeginRead(uint32_t pageId) = 0;

        /** @brief 完了した読み込み（失敗も含む）を out へ足す。完了したものは二度返さない */
        virtual void CollectCompleted(VariableArray<GeometryPageReadResult> &out) = 0;

        /**
         * @brief ページの読み込みが実際に読むファイルの範囲の大きさ（バイト。ヘッダ・クラスタの記録を含む）
         *
         * 1 フレームの読みの量の上限はこの値で数える。分からなければ 0（呼び出し側は結果の中身の大きさで代える）。
         */
        virtual uint64_t GetPageReadBytes(uint32_t pageId) const
        {
            (void)pageId;
            return 0;
        }
    };
} // namespace NorvesLib::Core::Rendering::MegaGeometry
