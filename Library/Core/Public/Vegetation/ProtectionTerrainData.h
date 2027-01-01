// 地形に付属する凍結の格子と保護領域をまとめ、JSON の領域一覧を読み込む。
#pragma once

#include "Vegetation/ProtectionRegionSet.h"
#include "Container/Span.h"
#include "Container/String.h"

namespace NorvesLib::Core
{
    class JsonValue;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Vegetation
{
    struct ProtectionStrengthGrid
    {
        double OriginX = 0, OriginZ = 0; // 標本 (0, 0) のワールド座標。
        double Spacing = 0; // 標本間の距離（m）。X と Z で共通。
        uint32_t Columns = 0, Rows = 0;
        Container::VariableArray<uint8_t> Samples; // Z の行ごとに X の昇順。0～255 が強さ 0～1 に対応する。

        /** @brief 標本の範囲内では双線形補間し、範囲外と空の格子では 0 を返す。 */
        float Sample(double x, double z) const;
    };

    struct ProtectionTerrainData
    {
        ProtectionStrengthGrid FreezeGrid;
        ProtectionRegionSet Regions;
    };

    inline constexpr char ProtectionRegionListFormat[] = "protection_regions.v0";

    /** @brief 領域の配列を読む。失敗時は out を空にし、誤りの場所と理由を outError に書く。 */
    bool ParseProtectionRegions(const JsonValue& regions, Container::VariableArray<ProtectionRegion>& out,
                                Container::AnsiString& outError);

    /** @brief format と regions を持つ UTF-8 の JSON を読む。先頭の BOM は省略できる。 */
    bool ParseProtectionRegionList(Container::Span<const uint8_t> utf8Bytes, Container::VariableArray<ProtectionRegion>& out,
                                   Container::AnsiString& outError);
} // namespace NorvesLib::Core::Vegetation
