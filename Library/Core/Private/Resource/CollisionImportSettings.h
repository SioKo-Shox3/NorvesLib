#pragma once

#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::AssetImport
{
    enum class CollisionImportMode : uint8_t { None, Box, Capsule, Sphere, Convex, Compound, PerBoneCapsules };
    enum class CollisionImportCapsuleAxis : uint8_t { Up, Pca };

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

        bool operator==(const CollisionImportSettings&) const = default;
    };

    inline constexpr uint32_t CollisionImportSettingsCanonicalVersion = 1;

    // 版と形状の種類に続けて、その形状が使う値だけを並べる。None なら空の配列を返す。
    [[nodiscard]] Container::VariableArray<uint8_t> EncodeCanonicalCollisionSettings(const CollisionImportSettings& settings);
    // 衝突形状を作るときだけ、正規化したデータの長さと本体を FNV-1a で連結する。
    [[nodiscard]] uint64_t AppendCollisionImportSettingsHash(uint64_t hash, const CollisionImportSettings& settings);
} // namespace NorvesLib::Core::AssetImport
