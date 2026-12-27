// cook 前にメッシュを修復し、前後の形状と修復量を記録する。
// 位置と属性に番号を付け、縮退面・重複面と小さな成分を除き、頂点を詰めて無効な法線を作り直す。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    inline constexpr double MeshRepairMinimumNormalLength = 0.5;

    struct MeshRepairVertex
    {
        float Position[3] = {};
        float Normal[3] = {};
        float TexCoord[2] = {};
    };

    // 頂点と索引の範囲はそれぞれ配列の先頭からすき間なく並ぶ。索引は配列全体での頂点番号。
    struct MeshRepairGroup
    {
        uint32_t VertexStart = 0, VertexCount = 0, IndexStart = 0, IndexCount = 0;
    };

    struct MeshRepairOptions
    {
        bool bWeld = true, bRemoveDegenerate = true, bRebuildInvalidNormals = true, bDropSmallComponents = false;
        // 小さな成分を除くときは三角形数を正の整数、面積比を 0 より大きく 1 未満にする。
        uint32_t MaxComponentTriangles = 0;
        double MaxComponentAreaRatio = 0.0;
    };

    struct MeshRepairInput
    {
        Core::Container::Span<const MeshRepairVertex> Vertices;
        Core::Container::Span<const uint32_t> Indices;
        Core::Container::Span<const MeshRepairGroup> Groups; // 空なら全体を一つの範囲として扱う。
        // 溶接と重複判定では Normal を渡された値のまま比べる。変換で失われる元の値は ExtraAttributes で渡せる。
        // 比較用の属性を頂点ごとに ExtraAttributeStride 個ずつ並べる。
        Core::Container::Span<const float> ExtraAttributes;
        uint32_t ExtraAttributeStride = 0;
    };

    struct MeshRepairTopology
    {
        uint32_t TriangleCount = 0, VertexCount = 0, ComponentCount = 0;
        uint64_t BoundaryEdgeCount = 0, NonManifoldEdgeCount = 0;
    };

    struct MeshRepairReport
    {
        MeshRepairTopology Input, Output;
        uint32_t RebuiltNormalCount = 0, UnresolvedNormalCount = 0;
        uint32_t RemovedDegenerateTriangleCount = 0, RemovedDuplicateTriangleCount = 0;
        double RemovedTriangleArea = 0.0; // 縮退面と重複面の合計面積
        uint32_t RemovedComponentCount = 0, RemovedComponentTriangleCount = 0;
        double RemovedComponentArea = 0.0;
    };

    struct MeshRepairResult
    {
        Core::Container::VariableArray<MeshRepairVertex> Vertices;
        Core::Container::VariableArray<uint32_t> Indices;
        Core::Container::VariableArray<MeshRepairGroup> Groups; // 空になった範囲も入力順に残す。
        Core::Container::VariableArray<uint32_t> VertexSources; // 出力頂点に対応する入力の頂点番号
        MeshRepairReport Report;
    };

    [[nodiscard]] bool IsRepairableNormal(const float (&normal)[3]) noexcept;
    // 失敗した場合は out を保ち、理由を error に返す。
    [[nodiscard]] bool RepairMesh(const MeshRepairInput& input, const MeshRepairOptions& options,
                                  MeshRepairResult& out, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
