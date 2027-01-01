#pragma once

#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include <cstdint>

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
        Container::VariableArray<GrassFieldChunkRenderData> Chunks;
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
