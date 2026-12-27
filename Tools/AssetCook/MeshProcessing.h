// メッシュの修復と簡略化を行い、処理前後の形状を記録する。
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

    struct MeshSimplifyOptions
    {
        // 目標は三角形数と割合のどちらか一方を指定する。指定しない方は 0 にする。
        uint32_t TargetTriangles = 0;
        double TargetRatio = 0.0; // 入力の三角形数に掛ける割合 (0, 1]
        double MaxError = 0.01;   // 使用する頂点の境界ボックスの対角に対する比
        double NormalWeight = 0.2, TexCoordWeight = 0.1;
        bool bLockBoundary = true, bPermissive = false;
    };

    struct MeshSimplifyReport
    {
        MeshRepairTopology Input, Output;
        uint32_t TargetTriangleCount = 0;
        double ErrorRelative = 0.0; // MaxError と同じ尺度
        double ErrorAbsolute = 0.0; // 頂点座標と同じ単位
        // 溶接前の各使用頂点から簡略化後の面の最近点を調べ、最短距離との差が ErrorAbsolute + 境界ボックスの対角 × 1e-6
        // 以内の候補で法線の角度と UV0 の距離を別々に最小化し、それぞれ全頂点での最大値を記録する。
        double MaxNormalAngleDegrees = 0.0, MaxTexCoordDistance = 0.0;
        uint32_t Milliseconds = 0; // 呼び出し側で記録する。

        [[nodiscard]] bool ReachedTarget() const { return Output.TriangleCount <= TargetTriangleCount; }
        [[nodiscard]] bool HasCrack() const { return Output.BoundaryEdgeCount > Input.BoundaryEdgeCount; }
    };

    struct MeshSimplifyResult
    {
        Core::Container::VariableArray<MeshRepairVertex> Vertices;
        Core::Container::VariableArray<uint32_t> Indices;
        Core::Container::VariableArray<MeshRepairGroup> Groups; // 空になった範囲も入力順に残す。
        Core::Container::VariableArray<uint32_t> VertexSources; // 出力頂点に対応する入力の頂点番号
        MeshSimplifyReport Report;
    };

    [[nodiscard]] bool IsRepairableNormal(const float (&normal)[3]) noexcept;
    // 失敗した場合は out を保ち、理由を error に返す。
    [[nodiscard]] bool RepairMesh(const MeshRepairInput& input, const MeshRepairOptions& options,
                                  MeshRepairResult& out, Core::Container::AnsiString& error);
    // 目標に届かなくても成功とする。失敗した場合は out を保ち、理由を error に返す。
    [[nodiscard]] bool SimplifyMesh(const MeshRepairInput& input, const MeshSimplifyOptions& options,
                                    MeshSimplifyResult& out, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
