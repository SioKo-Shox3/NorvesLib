#pragma once

#include "AI/Navigation/NavGridBaker.h"
#include "Asset/CookedNavFormat.h"

// 焼いたナビゲーションタイルと NVNAV v0 の相互変換。
namespace NorvesLib::Modules::AI
{
    /// NVNAV に記録された焼き設定を戻す。ClearanceApronCells には既定値を使う。
    [[nodiscard]] NavBakeSettings ToNavBakeSettings(const Core::Asset::CookedNavBakeSettings& settings);

    /// 焼き設定から NVNAV に記録する項目を取り出す。
    [[nodiscard]] Core::Asset::CookedNavBakeSettings ToCookedNavBakeSettings(const NavBakeSettings& settings);

    /// 同じ格子上で焼いたタイルを NVNAV に書き出す。失敗時は outBytes を空にする。
    [[nodiscard]] Core::Asset::CookedNavWriteStatus WriteNavTilesToCookedNav(
        Core::Container::Span<const NavTile> tiles, uint64_t sourceTerrainHash,
        const NavBakeSettings& settings, Core::Container::VariableArray<uint8_t>& outBytes);

    /// タイル表の指定位置からタイルを復元する。失敗時は outTile を保持する。
    [[nodiscard]] bool ReadNavTileFromCookedNav(const Core::Asset::CookedNavData& nav, uint32_t tileIndex, NavTile& outTile);
} // namespace NorvesLib::Modules::AI
