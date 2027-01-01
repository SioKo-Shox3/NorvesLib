#pragma once

// NVCOL v0 の衝突形状とファイル形式、読み書きの入口を定義する。
#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Quaternion.h"
#include "Math/TriangleMesh.h"
#include "Math/Vector3.h"
#include "Math/Vector4.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    namespace CookedCollisionFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'C', 'O', 'L', 'v', '0', '\0'};
        inline constexpr size_t MagicSize = sizeof(Magic);
        inline constexpr uint16_t VersionMajor = 0;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t HeaderSize = 96;
        inline constexpr uint32_t ShapeRecordSize = 72;
        inline constexpr uint32_t TriangleMeshFlag = 1u;
        inline constexpr uint32_t TriangleMeshHeaderSize = 64;
        inline constexpr uint32_t SectionAlignment = 16;
        inline constexpr AssetPackageFourCC PackageEntryType = MakeAssetPackageFourCC('C', 'o', 'l', '0');
        inline constexpr const char* ManifestFormat = "nvcol.v0.shapes";
        inline constexpr uint32_t MaxShapeCount = 4096;
        inline constexpr uint32_t MaxConvexVerticesPerShape = 256;
        inline constexpr uint32_t MaxConvexPlanesPerShape = 512;
        inline constexpr uint32_t MaxJointNameBytes = 256;

        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t HeaderSize = 8;
            inline constexpr size_t VersionMajor = 12;
            inline constexpr size_t VersionMinor = 14;
            inline constexpr size_t EndianMarker = 16;
            inline constexpr size_t Flags = 20;
            inline constexpr size_t FileSize = 24;
            inline constexpr size_t PayloadHash = 32;
            inline constexpr size_t ShapeCount = 40;
            inline constexpr size_t ShapeRecordSize = 44;
            inline constexpr size_t ConvexVertexCount = 48;
            inline constexpr size_t ConvexPlaneCount = 52;
            inline constexpr size_t StringTableSize = 56;
            inline constexpr size_t Reserved0 = 60;
            inline constexpr size_t ShapeTableOffset = 64;
            inline constexpr size_t ConvexVertexOffset = 72;
            inline constexpr size_t ConvexPlaneOffset = 80;
            inline constexpr size_t StringTableOffset = 88;
        } // HeaderOffset

        namespace ShapeRecordOffset
        {
            inline constexpr size_t Kind = 0;
            inline constexpr size_t Reserved0 = 1;
            inline constexpr size_t JointNameOffset = 4;
            inline constexpr size_t JointNameLength = 8;
            inline constexpr size_t Position = 12;
            inline constexpr size_t Rotation = 24;
            inline constexpr size_t Dimensions = 40;
            inline constexpr size_t ConvexVertexFirst = 52;
            inline constexpr size_t ConvexVertexCount = 56;
            inline constexpr size_t ConvexPlaneFirst = 60;
            inline constexpr size_t ConvexPlaneCount = 64;
            inline constexpr size_t Reserved1 = 68;
            inline constexpr size_t TriangleMeshIndex = Reserved1; // 種類 4 だけがこの欄を使う。
        } // ShapeRecordOffset

        static_assert(MagicSize == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::StringTableOffset + sizeof(uint64_t) == HeaderSize);
        static_assert(ShapeRecordOffset::Reserved1 + sizeof(uint32_t) == ShapeRecordSize);
    } // CookedCollisionFormatV0

    enum class CookedCollisionShapeKind : uint8_t
    {
        Sphere = 0,
        Box = 1,
        Capsule = 2,
        Convex = 3,
        TriangleMesh = 4,
    };

    struct CookedCollisionShape
    {
        CookedCollisionShapeKind Kind = CookedCollisionShapeKind::Sphere;
        Math::Vector3 Position; // 資産空間での形の局所原点。
        Math::Quaternion Rotation; // 局所軸から資産空間への回転。
        // 球は半径、箱は各軸の半寸法、カプセルは半径と局所 +Y 軸の半高。残りの成分、凸包、三角形メッシュはゼロ。
        Math::Vector3 Dimensions;
        Container::String JointName; // 空なら関節なし。
        uint32_t ConvexVertexFirst = 0;
        uint32_t ConvexVertexCount = 0;
        uint32_t ConvexPlaneFirst = 0;
        uint32_t ConvexPlaneCount = 0;
        uint32_t TriangleMeshIndex = 0;
    };

    struct CookedCollisionData
    {
        Container::VariableArray<CookedCollisionShape> Shapes;
        Container::VariableArray<Math::Vector3> ConvexVertices; // 形の局所空間。
        // 形の局所空間での (nx, ny, nz, d)。n は外向きの単位法線で、内側は n·p + d ≤ 0。
        Container::VariableArray<Math::Vector4> ConvexPlanes;
        Container::VariableArray<Math::TriangleMesh> TriangleMeshes; // 関節を持たない三角形メッシュを形の順に格納する。
    };

    enum class CookedCollisionParseStatus : uint8_t
    {
        Success,
        InvalidBlob,
        HeaderTooSmall,
        BadMagic,
        UnsupportedVersion,
        EndianMismatch,
        HeaderSizeMismatch,
        UnknownFlags,
        FileSizeMismatch,
        ReservedFieldNonZero,
        RecordSizeMismatch,
        CountOutOfRange,
        TableLayoutMismatch,
        PayloadHashMismatch,
        UnknownShapeKind,
        NonFiniteValue,
        InvalidRotation,
        InvalidDimensions,
        ConvexRangeMismatch,
        InvalidConvexHull,
        StringOutOfRange,
        InvalidString,
        TriangleMeshSizeMismatch,
        TriangleMeshReferenceMismatch,
        TriangleMeshJointNotAllowed,
        TriangleMeshCountOutOfRange,
        TriangleMeshChunkRangeMismatch,
        TriangleMeshInvalidQuantization,
        TriangleMeshVertexIndexOutOfRange,
        TriangleMeshSurfaceIndexOutOfRange,
        TriangleMeshNeighborIndexOutOfRange,
        TriangleMeshDegenerateTriangle,
        TriangleMeshNeighborMismatch,
        TriangleMeshInvalidNodeData,
        TriangleMeshNodeIndexOutOfRange,
        TriangleMeshTreeCycle,
        TriangleMeshTreeTooDeep,
        TriangleMeshTreeCoverageMismatch,
        TriangleMeshTreeBoundsMismatch,
    };

    enum class CookedCollisionWriteStatus : uint8_t
    {
        Success,
        CountOutOfRange,
        UnknownShapeKind,
        NonFiniteValue,
        InvalidRotation,
        InvalidDimensions,
        ConvexRangeMismatch,
        InvalidConvexHull,
        InvalidString,
        IntegerOverflow,
        InvalidTriangleMesh,
    };

    struct CookedCollisionParseResult
    {
        CookedCollisionParseStatus Status = CookedCollisionParseStatus::InvalidBlob;
        CookedCollisionData Collision{};
        uint64_t PayloadHash = 0;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedCollisionParseStatus::Success;
        }
    };

    // ヘッダの直後からファイルの終わりまでのペイロードに FNV-1a64 を適用する。
    [[nodiscard]] constexpr uint64_t ComputeCookedCollisionPayloadHash(Container::Span<const uint8_t> payload) noexcept
    {
        uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
        for (size_t i = 0; i < payload.size(); ++i)
        {
            hash ^= payload[i];
            hash *= AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    // 形の順に関節名を書き、続けてメッシュごとに表面名を書く。失敗時は出力を空にする。
    [[nodiscard]] CookedCollisionWriteStatus SerializeCookedCollision(
        const CookedCollisionData& data, Container::VariableArray<uint8_t>& outBytes);
    [[nodiscard]] CookedCollisionParseResult ParseCookedCollision(Container::Span<const uint8_t> bytes);
    [[nodiscard]] const char* GetCookedCollisionParseStatusName(CookedCollisionParseStatus status) noexcept;
    [[nodiscard]] const char* GetCookedCollisionWriteStatusName(CookedCollisionWriteStatus status) noexcept;
} // NorvesLib::Core::Asset
