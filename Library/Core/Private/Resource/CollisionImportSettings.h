#pragma once

#include "Container/Map.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::AssetImport
{
    enum class CollisionImportMode : uint8_t
    {
        None, Box, Capsule, Sphere, Convex, Compound, PerBoneCapsules, TriangleMesh = 7
    };
    enum class CollisionImportCapsuleAxis : uint8_t { Up, Pca };

    struct TriangleMeshImportSettings
    {
        static constexpr size_t MaxSurfaceMappings = 1023; // 既定の表面に 1 件を残す。

        uint32_t MaxTrianglesPerChunk = 65536;
        double MaxQuantizationStep = 0.002;
        uint32_t MaxLeafTriangles = 4;
        Container::AnsiString Surface;
        // 材質名の途中に 0 があっても、UTF-8 の全バイトを比較する。
        Container::Map<Container::VariableArray<uint8_t>, Container::AnsiString> Surfaces;

        bool operator==(const TriangleMeshImportSettings&) const = default;
    };

    struct CollisionImportSettings
    {
        CollisionImportMode Mode = CollisionImportMode::None; // None では衝突形状を作らない。
        bool bBoxYawOnly = false;
        bool bBoxAabb = false;
        CollisionImportCapsuleAxis CapsuleAxis = CollisionImportCapsuleAxis::Up;
        double CapsuleRadiusPercentile = 0.9;
        uint32_t CompoundMaxParts = 8;
        double CompoundMinVolumeRatio = 0.8;
        uint32_t ConvexMaxVertices = 64;
        double PerBoneMinWeight = 0.3;
        TriangleMeshImportSettings TriangleMesh;

        bool operator==(const CollisionImportSettings&) const = default;
    };

    inline constexpr uint32_t CollisionImportSettingsCanonicalVersion = 1;
    inline constexpr uint32_t TriangleMeshBuildVersion = 1;

    // 版と形状の種類に続けて、その形状が使う値だけを並べる。None なら空の配列を返す。
    [[nodiscard]] Container::VariableArray<uint8_t> EncodeCanonicalCollisionSettings(const CollisionImportSettings& settings);
    // 衝突形状を作るときだけ、正規化したデータの長さと本体を FNV-1a で連結する。
    [[nodiscard]] uint64_t AppendCollisionImportSettingsHash(uint64_t hash, const CollisionImportSettings& settings);
} // namespace NorvesLib::Core::AssetImport
