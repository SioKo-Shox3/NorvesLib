// 地面に沿う匂いの帯の線分と描画値をゲームスレッドから描画スレッドへ渡す。
#pragma once

#include "Rendering/RenderExtension/RenderExtensionData.h"
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace NorvesLib::Core::Rendering
{
    /** ひとつの痕跡で描ける線分の最大数。 */
    inline constexpr uint32_t kScentTrailMaxSegments = 64;

    /** 世界の位置（m）と痕跡の始点からの弧長（m）を両端に持つ線分。 */
    struct ScentTrailSegment
    {
        float P0[3] = {0.0f, 0.0f, 0.0f}; ///< 線分の始点のワールド座標（m）。
        float S0 = 0.0f;                  ///< 痕跡の始点から P0 までの弧長（m）。
        float P1[3] = {0.0f, 0.0f, 0.0f}; ///< 線分の終点のワールド座標（m）。
        float S1 = 0.0f;                  ///< 痕跡の始点から P1 までの弧長（m）。
    };

    /**
     * 嗅いでいる間だけ描く地面沿いの帯の値。トリビアルにコピーでき、そのまま拡張データとして運ぶ。
     * 値は仮で、GR100 の指標で調整する。
     */
    struct ScentTrailRenderData
    {
        uint32_t SegmentCount = 0;            ///< 使用する線分数（0〜kScentTrailMaxSegments）。
        float Strength = 1.0f;                ///< 嗅いだ位置の匂いの強さ（0〜1）。
        float Alpha = 0.0f;                   ///< 嗅ぎのフェード（0〜1）。0 なら描かない。
        float BandWidth = 1.0f;               ///< 帯の全幅（m）。
        float ContrastDelta = 0.10f;          ///< 背景の輝度に付ける明暗差（display-linear）。
        float Tint[3] = {1.0f, 0.97f, 0.92f}; ///< 帯の低彩度の色味。輝度で正規化して使う。
        float PaintHeightMin = -0.3f;         ///< 痕跡の高さを基準にした塗り範囲の下端（m）。
        float PaintHeightMax = 1.5f;          ///< 痕跡の高さを基準にした塗り範囲の上端（m）。
        float FlowSpeed = 1.2f;               ///< 破線の流れる速さ（m/s）。目的地へ向かう向きが正。
        float Reserved[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f}; ///< 線分の配列を 16 バイト境界（オフセット 64）へそろえる詰め物。

        /** 痕跡を形作る線分。先頭から SegmentCount 本を使う。 */
        ScentTrailSegment Segments[kScentTrailMaxSegments] = {};
    };

    static_assert(std::is_trivially_copyable_v<ScentTrailRenderData>);
    static_assert(sizeof(ScentTrailSegment) == 32);
    static_assert(offsetof(ScentTrailRenderData, Segments) == 64);
    static_assert(sizeof(ScentTrailRenderData) == 64 + sizeof(ScentTrailSegment) * kScentTrailMaxSegments);
    static_assert(sizeof(ScentTrailRenderData) % 16 == 0);

    /** 拡張データのキー。RenderWorld::SetExtensionArray で要素 1 個の配列として運ぶ。 */
    inline constexpr RenderExtensionDataKey<ScentTrailRenderData> kScentTrailRenderDataKey{
        Identity::Literal("ScentTrail", sizeof("ScentTrail") - 1)};

    /** RenderExtensionRegistry に登録する名前（Ext.<Game>.<Name> の形）。 */
    inline constexpr const char* kScentTrailExtensionName = "Ext.AI.ScentTrail";
} // 名前空間 NorvesLib::Core::Rendering
