// 変換・修復後のメッシュに衝突形状を当てはめ、NVCOL v0 に書き出す。
#include "CollisionCook.h"

#include "Asset/AssetManifest.h"
#include "Resource/ImportSettingsHash.h"

#include <meshoptimizer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Asset::CookedCollisionShapeKind;
    using Core::AssetImport::CollisionImportMode;
    using Core::AssetImport::CollisionImportSettings;
    using Core::AssetImport::ImportSettings;
    using Core::Container::AnsiString;
    using Core::Container::AnsiStringView;
    using Core::Container::VariableArray;

    const char* GetCollisionImportModeName(CollisionImportMode mode) noexcept
    {
        switch (mode)
        {
        case CollisionImportMode::None: return "none";
        case CollisionImportMode::Box: return "box";
        case CollisionImportMode::Capsule: return "capsule";
        case CollisionImportMode::Sphere: return "sphere";
        case CollisionImportMode::Convex: return "convex";
        case CollisionImportMode::Compound: return "compound";
        case CollisionImportMode::PerBoneCapsules: return "per_bone_capsules";
        case CollisionImportMode::TriangleMesh: return "triangle_mesh";
        }
        return "unknown";
    }

    const char* GetCollisionShapeKindName(CookedCollisionShapeKind kind) noexcept
    {
        switch (kind)
        {
        case CookedCollisionShapeKind::Sphere: return "sphere";
        case CookedCollisionShapeKind::Box: return "box";
        case CookedCollisionShapeKind::Capsule: return "capsule";
        case CookedCollisionShapeKind::Convex: return "convex";
        case CookedCollisionShapeKind::TriangleMesh: return "triangle_mesh";
        }
        return "unknown";
    }

    bool IsCollisionCookRequested(const ImportSettings& settings) noexcept
    {
        return settings.Collision.Mode != CollisionImportMode::None;
    }

    AnsiString MakeCollisionLogicalPath(AnsiStringView modelLogicalPath)
    {
        AnsiString path(modelLogicalPath);
        path += ".collision";
        return path;
    }

    bool ComputeCollisionCookSourceHash(uint64_t inputHash, const ImportSettings& settings, uint64_t& outHash)
    {
        // 当てはめには簡略化前のメッシュを使うため、LOD の設定は結果に影響しない。
        ImportSettings source = settings;
        source.Lod = {};
        const auto base = AppendImportSettingsHash(inputHash, true, source);
        if (!base.bValid)
        {
            return false;
        }
        uint64_t hash = AppendCollisionImportSettingsHash(base.Value, settings.Collision);
        for (size_t i = 0; i < sizeof(CollisionCookAlgorithmVersion); ++i)
        {
            const auto byte = static_cast<uint8_t>(CollisionCookAlgorithmVersion >> (i * 8));
            hash = (hash ^ byte) * Core::Asset::AssetPackageFormatV1::Fnv1a64Prime;
        }
        outHash = hash;
        return true;
    }

    void FillCollisionReference(AnsiStringView modelLogicalPath, uint64_t sourceHash,
                                Core::Asset::AssetCookedReference& reference)
    {
        reference.LogicalPath = MakeCollisionLogicalPath(modelLogicalPath);
        reference.Kind = Core::Asset::AssetKind::Collision;
        reference.Format = Core::Asset::CookedCollisionFormatV0::ManifestFormat;
        reference.EntryType = Core::Asset::CookedCollisionFormatV0::PackageEntryType;
        reference.EntryTypeText = Core::Asset::FormatAssetPackageFourCCText(reference.EntryType);
        reference.SourceHash = sourceHash;
        reference.SourceHashHex = Core::Asset::FormatAssetHashHex(sourceHash);
        reference.CookedVersion = 0;
    }

    namespace
    {
        bool MakeFitOptions(const CollisionImportSettings& settings, CollisionFitOptions& options)
        {
            using Axis = Core::AssetImport::CollisionImportCapsuleAxis;
            switch (settings.Mode)
            {
            case CollisionImportMode::Box:
                options.Mode = CollisionFitMode::Box;
                options.Box = {settings.bBoxYawOnly, settings.bBoxAabb};
                return true;
            case CollisionImportMode::Capsule:
                options.Mode = CollisionFitMode::Capsule;
                options.Capsule.Axis = settings.CapsuleAxis == Axis::Pca
                    ? CollisionCapsuleAxis::Pca : CollisionCapsuleAxis::Up;
                options.Capsule.RadiusPercentile = static_cast<float>(settings.CapsuleRadiusPercentile);
                return settings.CapsuleAxis == Axis::Up || settings.CapsuleAxis == Axis::Pca;
            case CollisionImportMode::Sphere:
                options.Mode = CollisionFitMode::Sphere;
                return true;
            case CollisionImportMode::Convex:
                options.Mode = CollisionFitMode::Convex;
                options.Convex.MaxVertices = settings.ConvexMaxVertices;
                return true;
            case CollisionImportMode::Compound:
                options.Mode = CollisionFitMode::Compound;
                options.Compound = {settings.CompoundMaxParts, static_cast<float>(settings.CompoundMinVolumeRatio)};
                return true;
            case CollisionImportMode::PerBoneCapsules:
                options.Mode = CollisionFitMode::PerBoneCapsules;
                options.Capsule.RadiusPercentile = static_cast<float>(settings.CapsuleRadiusPercentile);
                options.PerBone.MinWeight = static_cast<float>(settings.PerBoneMinWeight);
                return true;
            case CollisionImportMode::TriangleMesh:
            case CollisionImportMode::None:
                return false;
            }
            return false;
        }

        CollisionFitResult FitWelded(const CollisionFitInput& input, const CollisionFitOptions& options)
        {
            const size_t count = input.Positions.size() / 3;
            const bool bSkin = !input.JointIndices.empty() || !input.JointWeights.empty();
            if (count > UINT32_MAX)
            {
                return {};
            }
            if (count == 0 || input.Positions.size() % 3 != 0 || input.Indices.empty() ||
                input.Indices.size() % 3 != 0 ||
                std::any_of(input.Indices.begin(), input.Indices.end(), [count](uint32_t i) { return i >= count; }))
            {
                return FitCollision(input, options);
            }
            if (bSkin && (input.JointIndices.size() != count * 4 || input.JointWeights.size() != count * 4))
            {
                // 骨ごとの当てはめでは、情報の欠落と配列の不整合を区別する。
                return options.Mode == CollisionFitMode::PerBoneCapsules ? FitCollision(input, options) : CollisionFitResult{};
            }

            // 各列をバイト単位で比較するので、符号付きのゼロをそろえる。非有限値は当てはめ側で検出する。
            const auto normalizeZero = [](float value) { return value == 0.0f ? 0.0f : value; };
            VariableArray<float> positions(input.Positions.size()), weights(input.JointWeights.size());
            std::transform(input.Positions.begin(), input.Positions.end(), positions.begin(), normalizeZero);
            if (bSkin)
            {
                std::transform(input.JointWeights.begin(), input.JointWeights.end(), weights.begin(), normalizeZero);
            }
            const meshopt_Stream streams[] = {
                {positions.data(), 3 * sizeof(float), 3 * sizeof(float)},
                {input.JointIndices.data(), 4 * sizeof(uint32_t), 4 * sizeof(uint32_t)},
                {weights.data(), 4 * sizeof(float), 4 * sizeof(float)},
            };
            // 三角形の索引を渡さず全頂点を入力順に走査し、最初に現れた順に番号を割り当てる。
            VariableArray<uint32_t> remap(count);
            const size_t unique = meshopt_generateVertexRemapMulti(
                remap.data(), nullptr, count, count, streams, bSkin ? 3 : 1);
            if (unique == count)
            {
                return FitCollision({positions, input.Indices, input.JointIndices, weights, input.JointNames}, options);
            }
            VariableArray<uint32_t> indices(input.Indices.size()), joints;
            meshopt_remapIndexBuffer(indices.data(), input.Indices.data(), indices.size(), remap.data());
            meshopt_remapVertexBuffer(positions.data(), positions.data(), count, streams[0].size, remap.data());
            positions.resize(unique * 3);
            if (bSkin)
            {
                joints.resize(unique * 4);
                meshopt_remapVertexBuffer(joints.data(), input.JointIndices.data(), count, streams[1].size, remap.data());
                meshopt_remapVertexBuffer(weights.data(), weights.data(), count, streams[2].size, remap.data());
                weights.resize(unique * 4);
            }
            return FitCollision({positions, indices, joints, weights, input.JointNames}, options);
        }

        const char* FitFailureReason(CollisionFitStatus status)
        {
            switch (status)
            {
            case CollisionFitStatus::InvalidInput:
                return "頂点の座標、三角形の索引、関節の番号と重みを確認してください。";
            case CollisionFitStatus::InvalidOptions:
                return "collision の mode と、その形状に指定できる設定値を確認してください。";
            case CollisionFitStatus::NoGeometry:
                return "三角形がありません。取り込みと修復の後に面が残るか確認してください。";
            case CollisionFitStatus::MissingSkin:
                return "関節の情報がありません。per_bone_capsules は骨格つきのモデルでだけ使えます。";
            case CollisionFitStatus::NoBoneShapes:
                return "骨ごとの形状が一つもできませんでした。perBone の minWeight を下げてください。";
            case CollisionFitStatus::DegenerateHull:
                return "凸包がつぶれています。平らなメッシュには box などを使ってください。";
            case CollisionFitStatus::Success:
                break;
            }
            return "形状を当てはめられませんでした。";
        }

        Core::Asset::CookedCollisionData MakeCollisionData(const CollisionFitResult& fit)
        {
            Core::Asset::CookedCollisionData data;
            data.Shapes.reserve(fit.Shapes.size());
            for (const auto& shape : fit.Shapes)
            {
                auto& cooked = data.Shapes.emplace_back();
                // CollisionFitShapeKind の値は NVCOL v0 の形状種別と共通。
                cooked.Kind = static_cast<CookedCollisionShapeKind>(shape.Kind);
                cooked.Position = shape.Center;
                cooked.Rotation = shape.Rotation;
                cooked.Dimensions = shape.Dimensions;
                cooked.JointName = shape.JointName;
                if (cooked.Kind == CookedCollisionShapeKind::Convex)
                {
                    cooked.ConvexVertexFirst = static_cast<uint32_t>(data.ConvexVertices.size());
                    cooked.ConvexVertexCount = static_cast<uint32_t>(shape.HullVertices.size());
                    cooked.ConvexPlaneFirst = static_cast<uint32_t>(data.ConvexPlanes.size());
                    cooked.ConvexPlaneCount = static_cast<uint32_t>(shape.HullPlanes.size());
                    data.ConvexVertices.insert(data.ConvexVertices.end(), shape.HullVertices.begin(), shape.HullVertices.end());
                    data.ConvexPlanes.insert(data.ConvexPlanes.end(), shape.HullPlanes.begin(), shape.HullPlanes.end());
                }
            }
            return data;
        }

        AnsiString StepAdvice(float step)
        {
            // 表示した値をそのまま設定しても必要な単精度の値を下回らないようにする。
            char value[64];
            std::snprintf(value, sizeof(value), "%.9f", std::ceil(static_cast<double>(step) * 1e9) / 1e9);
            if (step > 1.0f)
            {
                return AnsiString("必要な格子の間隔は ") + value + " m で、maxQuantizationStep の上限 1 m を超えます。"
                       "モデルを原点に近づけるか、モデルを縮小するか、大きな三角形を分割してください。";
            }
            return AnsiString("collision.triangleMesh.maxQuantizationStep を ") + value + " 以上にしてください。";
        }

        // 木の葉の順に並んだ三角形から、除去後も使われている表面だけを採番する。
        void CompactSurfaces(Math::TriangleMesh& mesh)
        {
            VariableArray<uint16_t> remap(mesh.SurfaceNames.size(), UINT16_MAX);
            VariableArray<Core::Container::String> names;
            for (auto& triangle : mesh.Triangles)
            {
                auto& index = remap[triangle.Surface];
                if (index == UINT16_MAX)
                {
                    index = static_cast<uint16_t>(names.size());
                    names.push_back(std::move(mesh.SurfaceNames[triangle.Surface]));
                }
                triangle.Surface = index;
            }
            mesh.SurfaceNames = std::move(names);
        }

        void LogCollisionFit(AnsiStringView modelLogicalPath, const CollisionCookReport& report)
        {
            AnsiString line("COLLISION_FIT asset=");
            line += MakeCollisionLogicalPath(modelLogicalPath);
            line += " mode=";
            line += GetCollisionImportModeName(report.Mode);
            // 数値部分と各形状を個別に整形し、行全体の長さは制限しない。
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer),
                          " shapes=%zu solid_volume=%.9g shape_volume=%.9g volume_ratio=%.9g"
                          " hull_volume_retained=%.9g milliseconds=%u dimensions=",
                          report.Shapes.size(), report.SolidVolume, report.ShapeVolume, report.VolumeRatio,
                          report.HullVolumeRetained, report.Milliseconds);
            line += buffer;
            for (size_t i = 0; i < report.Shapes.size(); ++i)
            {
                const auto& shape = report.Shapes[i];
                const auto& d = shape.Dimensions;
                if (i != 0)
                {
                    line += ";";
                }
                line += GetCollisionShapeKindName(shape.Kind);
                switch (shape.Kind)
                {
                case CookedCollisionShapeKind::Sphere:
                    std::snprintf(buffer, sizeof(buffer), "(%.9g)", d.x);
                    break;
                case CookedCollisionShapeKind::Box:
                    std::snprintf(buffer, sizeof(buffer), "(%.9g,%.9g,%.9g)", d.x, d.y, d.z);
                    break;
                case CookedCollisionShapeKind::Capsule:
                    std::snprintf(buffer, sizeof(buffer), "(%.9g,%.9g)", d.x, d.y);
                    break;
                case CookedCollisionShapeKind::TriangleMesh:
                    std::snprintf(buffer, sizeof(buffer), "(%zu,%zu)", report.TriangleMesh.TriangleCount,
                                  report.TriangleMesh.ChunkCount);
                    break;
                case CookedCollisionShapeKind::Convex:
                    std::snprintf(buffer, sizeof(buffer), "(%u,%u)", shape.ConvexVertexCount, shape.ConvexPlaneCount);
                    break;
                }
                line += buffer;
            }
            line += "\n";
            if (report.Mode == CollisionImportMode::TriangleMesh)
            {
                const auto& mesh = report.TriangleMesh;
                line += "COLLISION_TRIANGLE_MESH asset=";
                line += MakeCollisionLogicalPath(modelLogicalPath);
                char fields[512];
                std::snprintf(fields, sizeof(fields),
                              " input_triangles=%zu triangles=%zu vertices=%zu chunks=%zu nodes=%zu max_tree_depth=%u"
                              " step=%.17g degenerate_triangles=%zu duplicate_triangles=%zu boundary_edges=%zu"
                              " ambiguous_edges=%zu surfaces=%zu\n",
                              mesh.InputTriangleCount, mesh.TriangleCount, mesh.VertexCount, mesh.ChunkCount,
                              mesh.NodeCount, mesh.MaxTreeDepth, mesh.Step, mesh.DegenerateTriangleCount,
                              mesh.DuplicateTriangleCount, mesh.BoundaryEdgeCount, mesh.AmbiguousEdgeCount, report.SurfaceCount);
                line += fields;
            }
            std::fwrite(line.data(), 1, line.size(), stderr);
        }
    }

    bool CookCollisionShapes(const CollisionFitInput& input, const CollisionImportSettings& settings,
                             AnsiStringView modelLogicalPath, CollisionCookResult& out, AnsiString& error,
                             CollisionTriangleSurfaces surfaces)
    {
        const auto fail = [&](const AnsiString& reason, const char* status)
        {
            error = AnsiString("衝突形状を作れませんでした(") + AnsiString(modelLogicalPath) + "): " + reason + " (" + status + ")";
            return false;
        };
        Core::Asset::CookedCollisionData data;
        CollisionCookReport report;
        report.Mode = settings.Mode;
        const auto start = std::chrono::steady_clock::now();
        if (settings.Mode == CollisionImportMode::TriangleMesh)
        {
            const auto& options = settings.TriangleMesh;
            auto built = BuildTriangleMesh({input.Positions, input.Indices, surfaces.Indices, surfaces.Names},
                                           {options.MaxTrianglesPerChunk, options.MaxQuantizationStep, options.MaxLeafTriangles});
            switch (built.Status)
            {
            case TriangleMeshBuildStatus::InvalidInput:
                return fail("頂点、索引、表面の対応が不正です。元のメッシュと "
                            "collision.triangleMesh.surfaces を確認してください。", "InvalidInput");
            case TriangleMeshBuildStatus::InvalidOptions:
                return fail("collision.triangleMesh の maxTrianglesPerChunk は 1～65536、maxLeafTriangles は 1～16、"
                            "maxQuantizationStep は 0 より大きく 1 以下にしてください。", "InvalidOptions");
            case TriangleMeshBuildStatus::NoTriangles:
                return fail("修復や格子への丸めの後に三角形が残りません。repair の設定を確認するか、"
                            "collision.triangleMesh.maxTrianglesPerChunk を小さくして塊を分けてください。", "NoTriangles");
            case TriangleMeshBuildStatus::TriangleTooLarge:
                return fail("1 枚の三角形が塊に収まりません。" + StepAdvice(built.RequiredStep), "TriangleTooLarge");
            case TriangleMeshBuildStatus::CoordinatesTooFar:
                return fail("頂点が原点から遠すぎます。origin.mode で原点を見直してください。" +
                            StepAdvice(built.RequiredStep), "CoordinatesTooFar");
            case TriangleMeshBuildStatus::ValidationFailed:
                return fail(AnsiString("三角形メッシュの検査に失敗しました（") + built.ValidationStatusName +
                            "）。元のメッシュを確認するか、collision.mode を box などに変更してください。", "ValidationFailed");
            case TriangleMeshBuildStatus::Success:
                break;
            }
            CompactSurfaces(built.Mesh);
            report.TriangleMesh = built.Report;
            report.SurfaceCount = built.Mesh.SurfaceNames.size();
            report.HullVolumeRetained = 0.0f;
            data.Shapes.emplace_back().Kind = CookedCollisionShapeKind::TriangleMesh;
            data.TriangleMeshes.push_back(std::move(built.Mesh));
        }
        else
        {
            CollisionFitOptions options;
            if (!MakeFitOptions(settings, options))
            {
                return fail(FitFailureReason(CollisionFitStatus::InvalidOptions),
                            GetCollisionFitStatusName(CollisionFitStatus::InvalidOptions));
            }
            const auto fit = FitWelded(input, options);
            if (!fit.Succeeded())
            {
                return fail(FitFailureReason(fit.Status), GetCollisionFitStatusName(fit.Status));
            }
            data = MakeCollisionData(fit);
            report.SolidVolume = fit.SolidVolume;
            report.ShapeVolume = fit.ShapeVolume;
            report.VolumeRatio = fit.VolumeRatio;
            report.HullVolumeRetained = fit.HullVolumeRetained;
        }
        VariableArray<uint8_t> payload;
        const auto writeStatus = SerializeCookedCollision(data, payload);
        if (writeStatus != Core::Asset::CookedCollisionWriteStatus::Success)
        {
            return fail("NVCOL v0 に書き出せませんでした。", GetCookedCollisionWriteStatusName(writeStatus));
        }
        const auto parsed = Core::Asset::ParseCookedCollision(payload);
        if (!parsed.Succeeded())
        {
            return fail("NVCOL v0 を読み戻せませんでした。", GetCookedCollisionParseStatusName(parsed.Status));
        }
        const auto& shapes = parsed.Collision.Shapes;
        if (!std::equal(shapes.begin(), shapes.end(), data.Shapes.begin(), data.Shapes.end(),
                        [](const auto& a, const auto& b) { return a.Kind == b.Kind && a.Dimensions == b.Dimensions; }))
        {
            return fail("読み戻した形状の数、種類、寸法が書き出した値と一致しません。", "ShapeMismatch");
        }

        report.Milliseconds = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
        report.Shapes.reserve(shapes.size());
        for (const auto& shape : shapes)
        {
            report.Shapes.push_back({shape.Kind, shape.Dimensions, shape.ConvexVertexCount,
                                     shape.ConvexPlaneCount, shape.JointName});
        }

        LogCollisionFit(modelLogicalPath, report);
        out.bRequested = true;
        out.Payload = std::move(payload);
        out.Report = std::move(report);
        return true;
    }
}
