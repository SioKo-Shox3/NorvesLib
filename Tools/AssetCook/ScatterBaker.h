// 散布の候補を、チャンクごとに独立した NVSCT v0 へ焼く。
#pragma once

#include "ScatterPlacement.h"

namespace NorvesLib::Tools::AssetCook
{
    struct ScatterChunkCoord
    {
        int32_t ChunkX = 0;
        int32_t ChunkZ = 0;
    };

    struct ScatterBakeDesc
    {
        ScatterPlacementParams Params;
        Core::Container::VariableArray<ScatterSpeciesRule> Species;
        uint64_t TerrainCookedHash = 0;
        // 焼く間だけ借りる。空なら自動配置だけを出力する。
        const Core::Scatter::ScatterEditSet* pEdits = nullptr;
    };

    struct ScatterBakeSpeciesStats
    {
        uint64_t InstanceCount = 0;
        uint64_t ExaminedCells = 0;
        uint64_t ThinnedCount = 0;
        bool bDensitySaturated = false;
    };

    struct ScatterBakeStats
    {
        // 入力の種と同じ順。選択した全チャンクの合計。
        Core::Container::VariableArray<ScatterBakeSpeciesStats> Species;
        // 一部のチャンクを焼く場合も全記録を数え、対象のない記録を ID 順に返す。
        uint64_t AppliedEditCount = 0;
        Core::Container::VariableArray<Core::Scatter::ScatterEditMiss> MissedEdits;
    };

    // 空の遮蔽物を、両入力形式で同じ float32 の値として種表へ写す。
    void CopyScatterSkyOccluder(const ScatterSpeciesRule& rule, Core::Asset::CookedScatterSpecies& species);

    // onlyChunks が空なら全チャンク。重複した座標は一度だけ焼く。
    // 失敗時は outBytes と stats を空にし、成功時は error を空にする。
    [[nodiscard]] bool BakeScatter(const ScatterBakeDesc& desc, const Core::Asset::CookedTerrainData& terrain,
                                  Core::Container::Span<const ScatterChunkCoord> onlyChunks,
                                  Core::Container::VariableArray<uint8_t>& outBytes,
                                  ScatterBakeStats* stats, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
