// 位置と索引の列から、隣接情報と境界の木を持つ三角形メッシュを作る。
#pragma once

#include "Container/Span.h"
#include "Math/TriangleMesh.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct TriangleMeshBuildInput
    {
        Core::Container::Span<const float> Positions;   // 頂点ごとに X、Y、Z の順。単位は m。
        Core::Container::Span<const uint32_t> Indices;  // 三角形ごとに頂点番号を 3 個ずつ並べる。
        Core::Container::Span<const uint16_t> SurfaceIndices; // 空なら全ての三角形に 0 を使う。
        Core::Container::Span<const Core::Container::String> SurfaceNames;
    };

    struct TriangleMeshBuildOptions
    {
        uint32_t MaxTrianglesPerChunk = Math::TriangleMeshMaxTrianglesPerChunk;
        double MaxQuantizationStep = 0.002; // 格子の間隔の上限（m）。
        uint32_t MaxLeafTriangles = 4;
    };

    enum class TriangleMeshBuildStatus : uint8_t
    {
        Success,
        InvalidInput,
        InvalidOptions,
        NoTriangles,
        TriangleTooLarge,
        CoordinatesTooFar,
        ValidationFailed
    };

    struct TriangleMeshBuildReport
    {
        size_t InputTriangleCount = 0;
        size_t TriangleCount = 0;
        size_t VertexCount = 0; // 塊をまたいで共有する頂点は、保存した個数を数える。
        size_t ChunkCount = 0;
        size_t NodeCount = 0;
        uint32_t MaxTreeDepth = 0; // 根の深さは 1。
        float Step = 0.0f;
        size_t DegenerateTriangleCount = 0;
        size_t DuplicateTriangleCount = 0;
        // 辺は向きを区別せず、同じ両端を持つものを 1 本と数える。
        size_t BoundaryEdgeCount = 0; // 1 枚だけが使う辺。
        size_t AmbiguousEdgeCount = 0; // 3 枚以上が使う辺、または 2 枚が同じ向きに使う辺。
    };

    struct TriangleMeshBuildResult
    {
        TriangleMeshBuildStatus Status = TriangleMeshBuildStatus::InvalidInput;
        Math::TriangleMesh Mesh; // 成功したときだけ検査済みのメッシュを返す。
        TriangleMeshBuildReport Report;
        float RequiredStep = 0.0f; // 大きすぎる三角形や遠すぎる座標を表すのに必要な間隔（m）。
        const char* ValidationStatusName = nullptr; // 検査に落ちたときの Math::TriangleMeshStatus の名前。

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == TriangleMeshBuildStatus::Success;
        }
    };

    [[nodiscard]] TriangleMeshBuildResult BuildTriangleMesh(const TriangleMeshBuildInput& input,
                                                           const TriangleMeshBuildOptions& options = {});
} // namespace NorvesLib::Tools::AssetCook
