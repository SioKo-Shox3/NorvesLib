// 洞窟の形と材質を表す構造体と、JSON を検査して読み込む関数を宣言する。
#pragma once

#include "Container/FixedArray.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct CaveTunnelPoint
    {
        Core::Container::FixedArray<double, 3> PositionM{0.0, 0.0, 0.0};
        double RadiusHorizontalM = 0.0;
        double RadiusVerticalM = 0.0;
    };

    struct CaveTunnelSpec
    {
        Core::Container::AnsiString Name;
        Core::Container::VariableArray<CaveTunnelPoint> Points;
        double FloorFlatness = 0.3;
    };

    enum class CaveRoomShape : uint8_t
    {
        Ellipsoid,
        RoundedBox
    };

    struct CaveRoomSpec
    {
        Core::Container::AnsiString Name;
        CaveRoomShape Shape = CaveRoomShape::Ellipsoid;
        Core::Container::FixedArray<double, 3> CenterM{0.0, 0.0, 0.0};
        Core::Container::FixedArray<double, 3> HalfExtentsM{0.0, 0.0, 0.0};
        double CornerRadiusM = 0.0;
        double YawDegrees = 0.0;
        double FloorFlatness = 0.3;
    };

    struct CavePillarPoint
    {
        Core::Container::FixedArray<double, 3> PositionM{0.0, 0.0, 0.0};
        double RadiusM = 0.0;
    };

    struct CavePillarSpec
    {
        Core::Container::VariableArray<CavePillarPoint> Points;
    };

    struct CaveMouthSpec
    {
        Core::Container::AnsiString Name;
        Core::Container::AnsiString TerrainHole;
        Core::Container::FixedArray<double, 3> PositionM{0.0, 0.0, 0.0};
        double YawDegrees = 0.0;
        double PitchDegrees = 0.0;
        double RadiusHorizontalM = 0.0;
        double RadiusVerticalM = 0.0;
        double InnerLengthM = 2.0;
        double OuterLengthM = 2.0;
        double FloorFlatness = 0.3;
    };

    struct CaveRoughnessSpec
    {
        double AmplitudeM = 0.0;
        double WavelengthM = 0.0;
        uint32_t Octaves = 2;
        double Gain = 0.5;
    };

    struct CaveStrataSpec
    {
        double ThicknessM = 0.0;
        double DepthM = 0.0;
        double EdgeRatio = 0.25;
    };

    // 名前と材質は UTF-8。各形の FloorFlatness には共通設定を反映した値が入る。
    struct CaveSpec
    {
        std::filesystem::path SpecPath;
        uint32_t Seed = 0;
        double CellSizeM = 0.5;
        double BlendM = 1.0;
        double FloorRoughnessScale = 0.25;
        CaveRoughnessSpec Roughness;
        CaveStrataSpec Strata;
        Core::Container::VariableArray<CaveTunnelSpec> Tunnels;
        Core::Container::VariableArray<CaveRoomSpec> Rooms;
        Core::Container::VariableArray<CavePillarSpec> Pillars;
        Core::Container::VariableArray<CaveMouthSpec> Mouths;
        Core::Container::AnsiString WallMaterial;
        Core::Container::AnsiString FloorMaterial;
        Core::Container::AnsiString CeilingMaterial;
    };

    // 凹凸と地層の段を合わせた壁の最大の出入りをメートルで返す。
    [[nodiscard]] double GetCaveMaxWallOffsetM(const CaveSpec& spec);

    [[nodiscard]] bool FailCaveSpec(const std::filesystem::path& specPath, const Core::Container::AnsiString& field,
                                    const Core::Container::AnsiString& reason, Core::Container::AnsiString& outError);

    // 失敗したときは outSpec を変えず、誤りの場所と理由を outError に書く。
    [[nodiscard]] bool ParseCaveSpec(Core::Container::Span<const uint8_t> bytes, const std::filesystem::path& specPath,
                                     CaveSpec& outSpec, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
