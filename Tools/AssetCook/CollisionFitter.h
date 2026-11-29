// メッシュの頂点と表面から、取り込み時の衝突形状を当てはめる。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Quaternion.h"
#include "Math/Vector3.h"
#include "Math/Vector4.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    enum class CollisionFitMode : uint8_t { Box, Capsule, Sphere, Compound, PerBoneCapsules, Convex };
    enum class CollisionCapsuleAxis : uint8_t { Up, Pca };
    // NVCOL v0 の形状種別に対応する。
    enum class CollisionFitShapeKind : uint8_t { Sphere = 0, Box = 1, Capsule = 2, Convex = 3 };

    struct CollisionBoxOptions { bool YawOnly = false; bool Aabb = false; };
    struct CollisionCapsuleOptions { CollisionCapsuleAxis Axis = CollisionCapsuleAxis::Up; float RadiusPercentile = 0.9f; };
    struct CollisionCompoundOptions { uint32_t MaxParts = 8; float MinVolumeRatio = 0.8f; };
    struct CollisionConvexOptions { uint32_t MaxVertices = 64; };
    struct CollisionPerBoneOptions { float MinWeight = 0.3f; };
    inline constexpr uint32_t MaxCollisionCompoundParts = 32;

    struct CollisionFitOptions
    {
        CollisionFitMode Mode = CollisionFitMode::Box;
        CollisionBoxOptions Box;
        CollisionCapsuleOptions Capsule;
        CollisionCompoundOptions Compound;
        CollisionConvexOptions Convex;
        CollisionPerBoneOptions PerBone;
        uint32_t SurfaceSampleCount = 20000;   // 面積に比例して取る表面標本の数。
        uint64_t Seed = 0x9E3779B97F4A7C15ull; // 標本を再現するための固定の種。
    };

    struct CollisionFitInput
    {
        Core::Container::Span<const float> Positions;   // 取り込みの変換を焼いた空間の、位置で溶接済みの頂点 XYZ。
        Core::Container::Span<const uint32_t> Indices;  // 三角形ごとに 3 個。
        // 骨ごとのカプセルで使う。索引と重みは頂点ごとに 4 本。
        Core::Container::Span<const uint32_t> JointIndices;
        Core::Container::Span<const float> JointWeights;
        Core::Container::Span<const Core::Container::String> JointNames; // 索引は関節名の数未満。
    };

    struct CollisionFitShape
    {
        CollisionFitShapeKind Kind = CollisionFitShapeKind::Box;
        Math::Vector3 Center;      // 入力と同じ空間。
        Math::Quaternion Rotation; // 局所の軸を入力空間へ回す。既定は単位回転。
        // 球は (半径, 0, 0)、箱は局所軸ごとの半寸法、カプセルは (半径, 円柱の半高, 0)、凸包は (0, 0, 0)。
        Math::Vector3 Dimensions;  // カプセルの軸は局所 +Y。
        Core::Container::String JointName;                       // 骨ごとのカプセルで使う。
        Core::Container::VariableArray<Math::Vector3> HullVertices; // 凸包の局所頂点。
        Core::Container::VariableArray<Math::Vector4> HullPlanes;   // 凸包の外向き平面 (nx, ny, nz, d)。内側は n·p+d ≤ 0。
    };

    enum class CollisionFitStatus : uint8_t
    {
        Success, InvalidInput, InvalidOptions, NoGeometry, MissingSkin, NoBoneShapes, DegenerateHull, NotImplemented
    };

    struct CollisionFitResult
    {
        CollisionFitStatus Status = CollisionFitStatus::InvalidInput;
        Core::Container::VariableArray<CollisionFitShape> Shapes;
        float SolidVolume = 0.0f;        // 最長辺を 32 分割したボクセル格子による中身の体積の見積もり。
        float ShapeVolume = 0.0f;        // 当てはめた形の体積の和。
        float VolumeRatio = 0.0f;        // 中身の体積を形の体積で割った値。
        float HullVolumeRetained = 1.0f; // 凸包の間引き後の体積を間引き前の体積で割った値。
        [[nodiscard]] bool Succeeded() const noexcept { return Status == CollisionFitStatus::Success; }
    };

    [[nodiscard]] CollisionFitResult FitCollision(const CollisionFitInput& input, const CollisionFitOptions& options);
    [[nodiscard]] const char* GetCollisionFitStatusName(CollisionFitStatus status) noexcept;
}
