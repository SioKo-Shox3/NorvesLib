// 連番のパストレーサーがシーンを組み立てるときに、基準カメラの周りの草を板と材質画像に変換する。
// 世界フィールドによる曲げ、GPU の枯れ度の層、濡れは反映しない。場の基礎の枯れ度は反映する。
#pragma once

#include "Rendering/GrassFieldRenderData.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/ViewClearance.h"
#include "Rendering/Wind.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // 実時間の光線が調べる 0x01〜0x20 のどのビットとも重ならず、パストレーサーの 0xff には含まれる。
    inline constexpr uint8_t GrassPathTracingInstanceMask = 0x40u;

    struct GrassPathTracingCardSettings
    {
        float RadiusMeters = 30.0f;
        uint32_t MaxTriangles = 200000u;
    };

    struct GrassPathTracingCardInput
    {
        const GrassFieldRenderData* Field = nullptr;
        Math::Vector3 CameraPosition;
        ViewClearanceParameters ViewClearance;
        WindParameters Wind;
        double GameTotalTime = 0.0;
    };

    struct GrassPathTracingCards
    {
        Container::VariableArray<Mesh3DVertex> Vertices;
        Container::VariableArray<uint32_t> Indices;
        uint32_t BladeCount = 0;         // 板にした株数。
        uint32_t DroppedBladeCount = 0;  // 三角形数の上限で除いた株数。
        uint32_t OverflowBladeCount = 0; // 各帯の生成容量を超えて記録できなかった株数。
    };

    // 根元が半径内にある株を近い順に 1 株 2 三角形にする。入力が不正なら出力を空にして false を返す。
    bool BuildGrassPathTracingCards(const GrassPathTracingCardInput& input,
        const GrassPathTracingCardSettings& settings, GrassPathTracingCards& out);

    struct GrassPathTracingAtlas
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Container::VariableArray<uint8_t> AlbedoPixels;    // RGBA8。RGB は sRGB、A は葉の内側で 255。
        Container::VariableArray<uint8_t> RoughnessPixels; // 線形の RGBA8。RGB は粗さ、A は 255。
    };

    // 板を作った場と同じ順で種を渡す。種の数が 1〜64 の範囲外なら出力を空にして false を返す。
    bool BuildGrassPathTracingAtlas(const Container::VariableArray<GrassSpeciesGpuData>& species,
        GrassPathTracingAtlas& out);
} // namespace NorvesLib::Core::Rendering
