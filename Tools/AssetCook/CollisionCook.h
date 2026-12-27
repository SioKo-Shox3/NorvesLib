// モデルから作る衝突形状の資産と、当てはめの記録を扱う。
#pragma once

#include "Asset/CookedCollisionFormat.h"
#include "CollisionFitter.h"
#include "Resource/ImportSettings.h"
#include <filesystem>

namespace NorvesLib::Core::Asset
{
    struct AssetCookedReference;
}

namespace NorvesLib::Tools::AssetCook
{
    inline constexpr uint32_t CollisionCookAlgorithmVersion = 1;

    struct CollisionCookShapeReport
    {
        Core::Asset::CookedCollisionShapeKind Kind = Core::Asset::CookedCollisionShapeKind::Sphere;
        Math::Vector3 Dimensions; // NVCOL v0 と同じ局所軸での寸法。
        uint32_t ConvexVertexCount = 0, ConvexPlaneCount = 0;
        Core::Container::String JointName;
    };

    struct CollisionCookReport
    {
        Core::AssetImport::CollisionImportMode Mode = Core::AssetImport::CollisionImportMode::None;
        Core::Container::VariableArray<CollisionCookShapeReport> Shapes;
        float SolidVolume = 0.0f, ShapeVolume = 0.0f, VolumeRatio = 0.0f, HullVolumeRetained = 1.0f;
        uint32_t Milliseconds = 0;
    };

    struct CollisionCookResult
    {
        bool bRequested = false;
        uint64_t SourceHash = 0;
        Core::Container::VariableArray<uint8_t> Payload; // ヘッダを含む NVCOL v0 全体。
        CollisionCookReport Report;
        Core::Container::VariableArray<std::filesystem::path> ExternalInputPaths; // 上書きを防ぐために正規化した入力パス。
    };

    [[nodiscard]] const char* GetCollisionImportModeName(Core::AssetImport::CollisionImportMode mode) noexcept;
    [[nodiscard]] const char* GetCollisionShapeKindName(Core::Asset::CookedCollisionShapeKind kind) noexcept;
    [[nodiscard]] bool IsCollisionCookRequested(const Core::AssetImport::ImportSettings& settings) noexcept;
    [[nodiscard]] Core::Container::AnsiString MakeCollisionLogicalPath(Core::Container::AnsiStringView modelLogicalPath);
    [[nodiscard]] bool ComputeCollisionCookSourceHash(uint64_t inputHash, const Core::AssetImport::ImportSettings& settings,
                                                      uint64_t& outHash);
    void FillCollisionReference(Core::Container::AnsiStringView modelLogicalPath, uint64_t sourceHash,
                                Core::Asset::AssetCookedReference& reference);

    // 変換・修復後の頂点を溶接して形状を作る。成功時だけ結果を更新し、SourceHash は呼び出し側が設定する。
    [[nodiscard]] bool CookCollisionShapes(const CollisionFitInput& input,
                                           const Core::AssetImport::CollisionImportSettings& settings,
                                           Core::Container::AnsiStringView modelLogicalPath, CollisionCookResult& out,
                                           Core::Container::AnsiString& error);
}
