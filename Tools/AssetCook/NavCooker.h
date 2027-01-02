// 地形・草・静的障害物からナビゲーション格子を焼く。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct NavCookResult
    {
        Core::Container::VariableArray<uint8_t> Bytes;
        Core::Container::AnsiString MissingGrassSpecies;
        uint64_t SourceHash = 0;
        uint64_t PayloadHash = 0;
        uint64_t SourceTerrainHash = 0;
        uint32_t TileCount = 0;
        uint64_t CellCount = 0;
        uint64_t BlockedCells = 0;
        uint64_t DirectionalCells = 0;
        uint64_t RegionCount = 0;
        uint64_t FootprintCount = 0;
        int64_t BakeMilliseconds = 0;
        bool bDirectionalSlopeEnabled = false;
        bool HasWater = false;
        bool HasGrass = false;
    };

    [[nodiscard]] bool CookNavSpecFile(const std::filesystem::path& specPath, NavCookResult& out,
                                       Core::Container::AnsiString& error);
    [[nodiscard]] bool RunNavCookCommand(int argc, char** argv, int& outExitCode);
}
