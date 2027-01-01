// 地形の全体格子から各種マスクを決定的に生成する API。
#pragma once

#include "HeightfieldImport.h"
#include "Asset/AssetPackageFormat.h"
#include "Environment/SunPath.h"

#include <cstdint>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    inline constexpr Core::Asset::AssetPackageFourCC TerrainMaskLayerFourCC = Core::Asset::MakeAssetPackageFourCC('M', 'S', 'K', '0');
    inline constexpr Core::Asset::AssetPackageFourCC TerrainSplat0LayerFourCC = Core::Asset::MakeAssetPackageFourCC('S', 'P', 'L', '0');
    inline constexpr Core::Asset::AssetPackageFourCC TerrainSplat1LayerFourCC = Core::Asset::MakeAssetPackageFourCC('S', 'P', 'L', '1');
    inline constexpr Core::Asset::AssetPackageFourCC TerrainGrassLayerFourCC = Core::Asset::MakeAssetPackageFourCC('G', 'R', 'S', '0');
    inline constexpr const char* TerrainMaskSemantic = "terrain.mask.r=wetness.g=dry_grass.b=road.a=rock";
    inline constexpr const char* TerrainSplatSemanticPrefix = "terrain.splat:";
    inline constexpr const char* TerrainGrassSemantic = "terrain.grass.density";

    struct TerrainBandRule
    {
        bool bEnabled = false;
        double Min = 0.0;
        double Max = 0.0;
        double Soft = 0.0;
    };

    struct TerrainNoiseRule
    {
        double Amplitude = 0.0;
        double ScaleM = 16.0;
    };

    struct TerrainWetnessRule
    {
        double FlowWeight = 0.5;
        double FlowRefCells = 2000.0;
        double LowWeight = 0.25;
        double LowFullM = 0.0;
        double LowZeroM = 8.0;
        double ConcaveWeight = 0.25;
        double ConcaveFullPerM = 0.05;
    };

    struct TerrainPuddleRule
    {
        double BlurSigmaM = 4.0;      // 高さの分離ガウスぼかしの σ [m]。0 ならぼかしとの差は 0。
        double BlurFullM = 0.25;      // ぼかした高さと元の高さの差がこの深さ [m] で項が 1。
        double BlurWeight = 0.4;      // 局所の凹みの重み [無次元]。
        double FillFullM = 0.15;      // 窪地を埋めた高さと元の高さの差がこの深さ [m] で項が 1。
        double FillWeight = 0.4;      // 窪地の深さの重み [無次元]。
        double FlowWeight = 0.2;      // 流れの集積の重み [無次元]。
        double FlowRefCells = 2000.0; // log1p(集積)/log1p(この標本数) で項が 1。
        double SlopeStartDeg = 2.0;   // 凹み度を下げ始める傾斜 [度]。
        double SlopeZeroDeg = 6.0;    // 凹み度が 0 になる傾斜 [度]。
        TerrainNoiseRule Noise{0.0, 8.0}; // 乗算雑音の振幅 [無次元] と格子間隔 [m]。
    };

    // 方位は +X が 0 度、+Z が 90 度。格子の外の地形（外周）が落とす影は含めない。
    struct TerrainEnvironmentRule
    {
        double LatitudeDeg = Core::Environment::SunPathSettings{}.LatitudeDegrees; // 緯度 [度、-90..90]。
        double NorthAzimuthOffsetDeg = Core::Environment::SunPathSettings{}.NorthAzimuthOffsetDegrees; // 北を指す方位 [度]。
        double WindYawDeg = 0.0;          // 卓越風が吹いていく方位 [度]。
        double FlowRefCells = 2000.0;     // 流れが 1 になる流入標本数 [個]。
        double SunRange = 1.0;            // 平地との日射比が 1 からこの値 [無次元] だけ離れると、日当たりは 0 か 1。
        double SunShadowSoftDeg = 3.0;    // 地形の影の境界を両側にぼかす角度 [度]。
        double WindBlurSigmaM = 24.0;     // 周囲の高さを求めるガウスぼかしの σ [m]。
        double WindReliefFullM = 4.0;     // 高さの項が ±1 になる周囲との高低差の絶対値 [m]。
        double WindReliefWeight = 0.5;    // 高さの項の重み [無次元]。
        double WindSlopeFullDeg = 30.0;   // 風に正対する斜面で向きの項が 1 になる傾斜 [度]。
        double WindSlopeWeight = 0.5;     // 向きの項の重み [無次元]。
        double SoilBlurSigmaM = 8.0;      // 凹みを求めるガウスぼかしの σ [m]。
        double SoilConcaveFullM = 0.5;    // 凹みの項が ±1 になる周囲との高低差の絶対値 [m]。
        double SoilSlopeStartDeg = 5.0;   // 土が浅くなり始める傾斜 [度]。
        double SoilSlopeZeroDeg = 45.0;   // 土がなくなる傾斜 [度]。
    };

    // 各配列は index = z * Width + x の順。日当たりには格子の外の地形（外周）の影を含めない。
    struct TerrainEnvironmentFields
    {
        Core::Container::VariableArray<uint8_t> Rgba; // 4 バイト/標本。R は流れ、G は日当たり、B は風当たり、A は土の深さ。
        Core::Container::VariableArray<double> SunExposure;  // 量子化前の日当たり [0..1]。
        Core::Container::VariableArray<double> WindExposure; // 量子化前の風当たり [0..1]。
        Core::Container::VariableArray<double> SoilDepth;    // 量子化前の土の深さ [0..1]。
    };

    struct TerrainDryGrassRule
    {
        double Base = 0.3;
        TerrainNoiseRule Noise;
    };

    struct TerrainRockRule
    {
        double SlopeStartDeg = 35.0;
        double SlopeFullDeg = 55.0;
    };

    struct TerrainSplatLayerRule
    {
        Core::Container::AnsiString Name;
        double Weight = 1.0;
        TerrainBandRule SlopeDeg;
        TerrainBandRule HeightM;
        TerrainBandRule Wetness;
        TerrainNoiseRule Noise;
    };

    struct TerrainGrassDensityRule
    {
        double Base = 1.0;
        double SlopeStartDeg = 25.0;
        double SlopeZeroDeg = 40.0;
        double WetStart = 0.8;
        double WetZero = 1.0;
        double RoadSuppress = 1.0;
        double RockSuppress = 1.0;
    };

    enum class TerrainPaintTarget : uint8_t { Wetness, DryGrass, Road, Rock, GrassDensity, Splat, Puddle };
    enum class TerrainPaintMode : uint8_t { Override, Multiply };

    struct TerrainPaintRule
    {
        TerrainPaintTarget Target = TerrainPaintTarget::Road;
        uint32_t SplatLayerIndex = 0;
        TerrainPaintMode Mode = TerrainPaintMode::Override;
        std::filesystem::path Path;
    };

    struct TerrainRecipe
    {
        TerrainWetnessRule Wetness;
        TerrainDryGrassRule DryGrass;
        TerrainRockRule Rock;
        Core::Container::VariableArray<TerrainSplatLayerRule> SplatLayers;
        TerrainGrassDensityRule GrassDensity;
        Core::Container::VariableArray<TerrainPaintRule> Paints;
        TerrainPuddleRule Puddle;
    };

    // index = z * Width + x。flip_z 適用済み。
    struct TerrainPaintImage
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Core::Container::VariableArray<uint8_t> Values;
        Core::Container::VariableArray<uint8_t> Alpha;
    };

    // 8bit PNG を値とアルファへ展開する。flipZ なら z 行を反転する。
    [[nodiscard]] bool DecodeTerrainPaintPng(Core::Container::Span<const uint8_t> pngBytes, bool flipZ,
                                             TerrainPaintImage& out, Core::Container::AnsiString& outError);

    // 全体格子の大きさは Width×Height、index = z * Width + x。
    struct TerrainMaskFields
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Core::Container::VariableArray<uint8_t> MaskRgba;   // 4 バイト/標本。
        Core::Container::VariableArray<uint8_t> Splat0Rgba; // splat が 1 層以上なら先頭の 4 層までを格納する。
        Core::Container::VariableArray<uint8_t> Splat1Rgba; // splat が 5 層以上なら 5 層目以降を格納する。
        Core::Container::VariableArray<uint8_t> GrassR8;    // 1 バイト/標本。
        Core::Container::VariableArray<Core::Container::AnsiString> SplatLayerNames;
        Core::Container::VariableArray<uint8_t> PuddleR8; // 凹み度を 1 バイト/標本で格納する。
    };

    // 各配列は index = z * Width + x。MSK0 の各値はペイント適用後、8bit 量子化前の値。
    struct TerrainMaskIntermediates
    {
        Core::Container::VariableArray<double> FlowAccumulation; // 自分を含めて流れ込む標本数 [1..Width*Height]。
        Core::Container::VariableArray<double> FilledHeightsM;   // 窪地を埋めた高さ [m]。元の高さ以上、格子の最高点以下。
        Core::Container::VariableArray<double> Wetness;          // MSK0 の R、湿り [0..1、無次元]。
        Core::Container::VariableArray<double> DryGrass;         // MSK0 の G、枯れ草 [0..1、無次元]。
        Core::Container::VariableArray<double> Road;             // MSK0 の B、道 [0..1、無次元]。
        Core::Container::VariableArray<double> Rock;             // MSK0 の A、岩 [0..1、無次元]。
        Core::Container::VariableArray<double> GrassDensity;     // 抑えとペイントを適用した草の密度 [無次元、0 以上、1 を超えることがある]。
    };

    // 自分を含む流入標本数と窪地を埋めた高さ [m] を index = z * Width + x の順で返す。
    // 入力と出力にはそれぞれ別の配列を使う。失敗時は両出力を空にする。
    [[nodiscard]] bool ComputeTerrainFlow(const TerrainHeightGrid& grid, Core::Container::VariableArray<double>& outAccumulation,
                                          Core::Container::VariableArray<double>& outFilledHeightsM, Core::Container::AnsiString& outError);

    // 全体格子と ComputeTerrainFlow の流入標本数から計算する。格子の外の地形（外周）の影は含めない。
    // threadCount が 0 ならハードウェアの並列数を使う。失敗時は outFields を変更しない。
    [[nodiscard]] bool ComputeTerrainEnvironment(const TerrainHeightGrid& grid, double cellSizeM, const TerrainEnvironmentRule& rule,
                                                 Core::Container::Span<const double> flowAccumulation, TerrainEnvironmentFields& outFields,
                                                 Core::Container::AnsiString& outError, uint32_t threadCount = 0);

    // paints は recipe.Paints と同じ数・順。結果はスレッド数に依らない。
    // threadCount が 0 ならハードウェアの並列数を使う。
    // outIntermediates を指定したときだけ途中の値を保存する。失敗時は両出力を変更しない。
    [[nodiscard]] bool ComputeTerrainMasks(const TerrainHeightGrid& grid, double cellSizeM, uint32_t seed,
                                           const TerrainRecipe& recipe, Core::Container::Span<const TerrainPaintImage> paints,
                                           TerrainMaskFields& outFields, Core::Container::AnsiString& outError, uint32_t threadCount = 0,
                                           TerrainMaskIntermediates* outIntermediates = nullptr);
} // namespace NorvesLib::Tools::AssetCook
