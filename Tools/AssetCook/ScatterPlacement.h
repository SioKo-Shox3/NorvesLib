// 地形上の散布を、種とセル座標だけから決定的に求める。
#pragma once

#include "Asset/CookedTerrainFormat.h"
#include "Asset/CookedScatterFormat.h"
#include "Asset/CookedTextureFormat.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Scatter/ScatterCell.h"
#include "Scatter/ScatterEdits.h"
#include "Vegetation/HabitatModel.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    // 散布と草の場で、JSON の欄と地形のチャンネルの対応を共有する。
    struct HabitatField
    {
        const char* Name;
        Core::Vegetation::HabitatCondition Condition;
        Core::Asset::AssetPackageFourCC Layer = 0;
        uint8_t Channel = 0;

        constexpr uint32_t Bit() const
        {
            return 1u << static_cast<uint32_t>(Condition);
        }
    };

    extern const HabitatField HabitatFields[Core::Vegetation::HabitatConditionCount];

    // 層を展開せずに、地形から値を取得できる条件を調べる。
    [[nodiscard]] uint32_t AvailableHabitatConditions(const Core::Asset::CookedTerrainData& terrain);
    // 全種が使う条件のうち、地形に値がないものをまとめて 1 行で知らせる。
    void WarnMissingHabitatConditions(uint32_t usedMask, uint32_t availableMask);

    struct ScatterDensitySource
    {
        bool bUseLayer = false;
        double Constant = 1.0;
        Core::Asset::AssetPackageFourCC FourCC = 0;
        uint8_t Channel = 0;
    };

    struct ScatterSpeciesRule
    {
        Core::Container::AnsiString Name;
        Core::Asset::ScatterRenderPath RenderPath = Core::Asset::ScatterRenderPath::Mega;
        Core::Container::VariableArray<Core::Container::AnsiString> LodMeshLogicalPaths;
        double MeshRadiusM = 0.5;
        double MinSpacingM = 0.0;
        ScatterDensitySource DensitySource;
        double BaseDensityPerM2 = 1.0;
        bool bHasHabitat = false;
        Core::Vegetation::HabitatRule Habitat;
        bool bHeightBandEnabled = false;
        double HeightMinM = 0.0;
        double HeightMaxM = 0.0;
        bool bSlopeBandEnabled = false;
        double SlopeMinDeg = 0.0;
        double SlopeMaxDeg = 90.0;
        bool bExcludeRoad = false;
        double RoadThreshold = 0.5;
        bool bWetnessBandEnabled = false;
        double WetnessMin = 0.0;
        double WetnessMax = 1.0;
        double ScaleMin = 1.0;
        double ScaleMax = 1.0;
        double SlopeFollow = 1.0;
        double BrightnessVariation = 0.0;
        bool bUseDryGrass = false;
        bool bCollision = false;
        double WindStiffness = 1.0;
        uint64_t WindPhaseSeed = 0;
        uint32_t SkyOccluderShape = 0;
        bool bSkyOccluderCanopy = false;
        double SkyOccluderRadiusMeters = 0.0;
        double SkyOccluderHeightMeters = 0.0;
        double SkyOccluderBaseRatio = 0.0;
        double SkyOccluderKappa = 0.0;
    };

    struct ScatterPlacementParams
    {
        uint64_t Seed = 0;
        double ChunkSizeM = 64.0;
        double OriginX = 0.0;
        double OriginZ = 0.0;
    };

    struct ScatterCandidate
    {
        double X = 0.0;
        double Y = 0.0;
        double Z = 0.0;
        float Normal[3] = {0.0f, 1.0f, 0.0f};
        double Yaw = 0.0;
        double Scale = 1.0;
        uint8_t Rank = 0;
        uint64_t SortKey = 0;
        uint8_t Tint[3] = {128, 128, 128};
        uint8_t Dry = 0;
        int64_t CellX = 0;
        int64_t CellZ = 0;
        // ID 順の修正記録の番号。自動配置のままなら SIZE_MAX。
        size_t EditIndex = SIZE_MAX;
    };

    struct ScatterPlacementStats
    {
        // チャンクと地形に重なるセル数。受理・間引きはチャンク所有の候補だけを数える。
        uint64_t ExaminedCells = 0;
        uint64_t AcceptedCount = 0;
        uint64_t ThinnedCount = 0;
        // 近傍の受理判定も含め、密度と最小間隔の積が飽和域に入ったか。
        bool bDensitySaturated = false;
    };

    class ScatterTerrainSampler
    {
    public:
        // 地形を値として保持し、格子と高さを検査する。散布に使う層はここでは展開しない。
        [[nodiscard]] bool Initialize(const Core::Asset::CookedTerrainData& terrain,
                                      Core::Container::AnsiString& error);
        // 指定の層があれば一度だけ展開する。層がない場合も true を返し、存在は HasLayerChannel で判定する。
        [[nodiscard]] bool LoadLayerIfPresent(Core::Asset::AssetPackageFourCC fourCC, Core::Container::AnsiString& error);
        // 指定した生育条件に使う層だけを展開する。地形にない層は読み飛ばす。
        [[nodiscard]] bool LoadHabitatLayers(uint32_t mask, Core::Container::AnsiString& error);
        // LoadHabitatLayers の後に呼ぶ。値が得られた条件だけにビットを立てる。
        [[nodiscard]] Core::Vegetation::HabitatSample SampleHabitat(double x, double z, uint32_t mask) const;
        // 同じ三角形の高さと面法線を一度に求める。
        [[nodiscard]] bool SampleSurface(double x, double z, double& y, float (&normal)[3]) const;
        // 全体格子の対角線を使い、メッシュと同じ世界座標の三角形上の高さを返す。
        [[nodiscard]] bool SampleHeight(double x, double z, double& y) const;
        // SampleHeight と同じ三角形の上向きの単位面法線を返す。
        [[nodiscard]] bool SampleNormal(double x, double z, float (&normal)[3]) const;
        // 展開済みの層のセル角の標本を双一次補間し、正規化したチャンネル値を返す。
        [[nodiscard]] bool SampleLayerChannel(Core::Asset::AssetPackageFourCC fourCC, uint8_t channel,
                                              double x, double z, float& value) const;
        // 展開済みの層に指定のチャンネルがあるかを返す。
        [[nodiscard]] bool HasLayerChannel(Core::Asset::AssetPackageFourCC fourCC, uint8_t channel) const;
        // 未初期化の標本化を失敗として扱う。
        [[nodiscard]] bool IsInitialized() const;
        // 地形の世界座標の外周を返す。標本化は外周を含む。
        [[nodiscard]] double GetMinX() const;
        [[nodiscard]] double GetMaxX() const;
        [[nodiscard]] double GetMinZ() const;
        [[nodiscard]] double GetMaxZ() const;

    private:
        struct Layer
        {
            Core::Asset::AssetPackageFourCC FourCC = 0;
            uint8_t Channels = 0;
            Core::Container::VariableArray<Core::Asset::CookedTextureData> Textures;
        };

        [[nodiscard]] bool Locate(double x, double z, uint32_t& tileIndex,
                                  uint32_t& column, uint32_t& row, double& fu, double& fv) const;

        Core::Asset::CookedTerrainData m_Terrain;
        Core::Container::VariableArray<Layer> m_Layers;
        bool m_bInitialized = false;
    };

    // 規則配置と配置一覧で同じ混合と種名の鍵を使う。
    using Core::Scatter::MixScatterSeed;
    using Core::Scatter::ScatterSpeciesKey;

    // 明示値が 0 のときだけ、最大の拡大を含めたメッシュの直径を間隔にする。
    [[nodiscard]] double ResolveScatterMinSpacing(const ScatterSpeciesRule& rule);

    // 順位、並べ替えの鍵、セル座標の順に比べる。
    [[nodiscard]] bool IsScatterCandidateBefore(const ScatterCandidate& a, const ScatterCandidate& b);

    // 書き出す幅でチャンクを選び、座標をそのチャンクに書き出せる範囲に収める。
    [[nodiscard]] int32_t FitScatterChunkAxis(double& position, double origin, float chunkSize, uint32_t gridCount);

    // 幅を float で正確に表せて、割り算で求めた index に座標をそのまま書き出せればその番号を、ほかは書き出す幅で選んだ番号を返す。
    // double の幅の格子の外にある座標は変えず、index をそのまま返す。
    [[nodiscard]] uint32_t FitScatterListAxis(double& position, double origin, double chunkSize, uint32_t gridCount, uint32_t index);

    // 変更は元の個体に、追加は初期値の個体に当てる。位置を指定したときだけ地形を読み直す。
    [[nodiscard]] bool ApplyScatterEdit(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                                        ScatterTerrainSampler& terrain, const Core::Scatter::ScatterEditRecord& edit,
                                        ScatterCandidate& candidate, Core::Container::AnsiString& error);

    // 自動配置で個体が残ったときだけ、個体と所属チャンクを返す。
    [[nodiscard]] bool PlaceScatterCell(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                                        ScatterTerrainSampler& terrain, int64_t cellX, int64_t cellZ,
                                        uint32_t gridCountX, uint32_t gridCountZ, ScatterCandidate& out,
                                        int32_t& chunkX, int32_t& chunkZ, bool& bPlaced, Core::Container::AnsiString& error);

    // 受理と局所最大は seed・種名・セルだけで決め、間引きの後に座標を書き出せる範囲に収める。
    // 種の条件に必要な層を初めて使うときに展開するため、同じ標本器を複数のスレッドから同時に渡せない。
    // 失敗時は out と stats を空にし、成功時は error を空にする。
    [[nodiscard]] bool PlaceScatterChunk(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                                         ScatterTerrainSampler& terrain, int32_t chunkX, int32_t chunkZ,
                                         uint32_t gridCountX, uint32_t gridCountZ,
                                         Core::Container::VariableArray<ScatterCandidate>& out,
                                         ScatterPlacementStats* stats, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
