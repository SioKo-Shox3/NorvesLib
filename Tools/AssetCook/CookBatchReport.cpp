#include "CookBatchReport.h"
#include "AssetCookOutput.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "CookManagedTransactionController.h"
#include <algorithm>
#include <charconv>
#include <cmath>
namespace NorvesLib::Tools::AssetCook
{
    namespace C = Core::Container;
    namespace
    {
        bool Add(uint64_t& total, uint64_t value)
        {
            if (value > UINT64_MAX - total)
            {
                return false;
            }
            total += value;
            return true;
        }
        C::AnsiString Number(uint64_t n)
        {
            char b[32];
            const auto r = std::to_chars(b, b + sizeof(b), n);
            return C::AnsiString(C::AnsiStringView(b, size_t(r.ptr - b)));
        }
        C::AnsiString Real(double value)
        {
            if (!std::isfinite(value))
            {
                return "null";
            }
            char buffer[64];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            return result.ec == std::errc{} ? C::AnsiString(C::AnsiStringView(buffer, size_t(result.ptr - buffer)))
                                           : C::AnsiString("null");
        }
        C::AnsiString Limit(uint64_t value)
        {
            return value == UINT64_MAX ? C::AnsiString("null") : Number(value);
        }
        C::AnsiString Quote(const C::AnsiString& text)
        {
            C::AnsiString out = "\"";
            for (char c : text)
            {
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                }
                if (static_cast<unsigned char>(c) < 32)
                {
                    const char* hex = "0123456789abcdef";
                    const unsigned byte = static_cast<unsigned char>(c);
                    out += "\\u00";
                    out += hex[byte >> 4];
                    out += hex[byte & 15];
                }
                else
                {
                    out += c;
                }
            }
            out += '"';
            return out;
        }
        C::AnsiString MissingTextures(const CookAssetReportRow& row, bool bJson)
        {
            if (!row.bMissingTexturesKnown)
            {
                return "null";
            }
            C::AnsiString out = bJson ? "[" : "";
            for (size_t i = 0; i < row.MissingTextures.size(); ++i)
            {
                if (i)
                {
                    out += ",";
                }
                out += bJson ? Quote(row.MissingTextures[i]) : row.MissingTextures[i];
            }
            if (bJson)
            {
                out += "]";
            }
            return out;
        }
        void AppendAnomalies(const CookAssetReportRow& row, C::AnsiString& json, C::AnsiString& md)
        {
            json += ",\"anomalies\":";
            if (!row.Metrics.Anomalies.bAnalyzed)
            {
                json += "null";
            }
            else
            {
                const auto& g = row.Metrics.Anomalies.Geometry;
                const auto invalidNormals = Number(g.InvalidNormalVertices);
                const auto zeroArea = Number(g.ZeroAreaTriangles);
                const auto uvOutOfRange = g.bHasTexCoords ? Number(g.UvOutOfRangeVertices) : C::AnsiString("null");
                const auto uvCovered = g.bHasTexCoords ? Number(g.UvCoveredTexels) : C::AnsiString("null");
                const auto uvOverlapped = g.bHasTexCoords ? Number(g.UvOverlappedTexels) : C::AnsiString("null");
                const auto uvRatio = g.bHasTexCoords ? Real(g.UvOverlapRatio) : C::AnsiString("null");
                const auto weightSumOff = g.bHasInfluences ? Number(g.WeightSumOffVertices) : C::AnsiString("null");
                const auto zeroInfluence = g.bHasInfluences ? Number(g.ZeroInfluenceVertices) : C::AnsiString("null");
                const auto quantizationError =
                    g.bHasInfluences ? Real(g.MaxWeightQuantizationError) : C::AnsiString("null");
                const auto lostSum = row.bHasLostWeights ? Real(row.LostWeightSum) : C::AnsiString("null");
                const auto lostMax = row.bHasLostWeights ? Real(row.LostWeightMax) : C::AnsiString("null");
                json += "{\"invalid_normals\":" + invalidNormals + ",\"zero_area_triangles\":" + zeroArea +
                        ",\"uv_out_of_range\":" + uvOutOfRange + ",\"uv_covered_texels\":" + uvCovered +
                        ",\"uv_overlapped_texels\":" + uvOverlapped + ",\"uv_overlap_ratio\":" + uvRatio +
                        ",\"weight_sum_off\":" + weightSumOff + ",\"zero_influence\":" + zeroInfluence +
                        ",\"max_weight_quantization_error\":" + quantizationError +
                        ",\"lost_weight_sum\":" + lostSum + ",\"lost_weight_max\":" + lostMax + "}";
                md += "  - anomalies: invalid_normals=" + invalidNormals + ", zero_area_triangles=" + zeroArea +
                      ", uv_out_of_range=" + uvOutOfRange + ", uv_overlap_ratio=" + uvRatio +
                      ", weight_sum_off=" + weightSumOff + ", zero_influence=" + zeroInfluence +
                      ", max_weight_quantization_error=" + quantizationError + ", lost_weight_sum=" + lostSum +
                      ", lost_weight_max=" + lostMax + ", missing_textures=" + MissingTextures(row, false) + "\n";
            }
            json += ",\"missing_textures\":" + MissingTextures(row, true);
        }
        C::AnsiString RepairTopologyJson(const MeshRepairTopology& topology)
        {
            return "{\"triangles\":" + Number(topology.TriangleCount) + ",\"vertices\":" + Number(topology.VertexCount) +
                   ",\"components\":" + Number(topology.ComponentCount) +
                   ",\"boundary_edges\":" + Number(topology.BoundaryEdgeCount) +
                   ",\"non_manifold_edges\":" + Number(topology.NonManifoldEdgeCount) + "}";
        }
        void AppendMeshTopology(const MeshRepairTopology& input, const MeshRepairTopology& output,
                                C::AnsiString& json, C::AnsiString& md)
        {
            json += "{\"input\":" + RepairTopologyJson(input) + ",\"output\":" + RepairTopologyJson(output);
            md += "triangles=" + Number(input.TriangleCount) + "->" + Number(output.TriangleCount) +
                  ", vertices=" + Number(input.VertexCount) + "->" + Number(output.VertexCount) +
                  ", components=" + Number(input.ComponentCount) + "->" + Number(output.ComponentCount) +
                  ", boundary_edges=" + Number(input.BoundaryEdgeCount) + "->" + Number(output.BoundaryEdgeCount) +
                  ", non_manifold_edges=" + Number(input.NonManifoldEdgeCount) + "->" + Number(output.NonManifoldEdgeCount);
        }
        void AppendMeshField(C::AnsiString& json, C::AnsiString& md,
                             const C::AnsiString& name, const C::AnsiString& value)
        {
            json += ",\"" + name + "\":" + value;
            md += ", " + name + "=" + value;
        }
        void AppendRepair(const CookAssetReportRow& row, C::AnsiString& json, C::AnsiString& md)
        {
            json += ",\"repair\":";
            if (!row.bHasMeshRepair)
            {
                json += "null";
                return;
            }
            const auto& repair = row.MeshRepair;
            md += "  - repair: ";
            AppendMeshTopology(repair.Input, repair.Output, json, md);
            AppendMeshField(json, md, "rebuilt_normals", Number(repair.RebuiltNormalCount));
            AppendMeshField(json, md, "unresolved_normals", Number(repair.UnresolvedNormalCount));
            AppendMeshField(json, md, "removed_degenerate_triangles", Number(repair.RemovedDegenerateTriangleCount));
            AppendMeshField(json, md, "removed_duplicate_triangles", Number(repair.RemovedDuplicateTriangleCount));
            AppendMeshField(json, md, "removed_triangle_area", Real(repair.RemovedTriangleArea));
            AppendMeshField(json, md, "removed_components", Number(repair.RemovedComponentCount));
            AppendMeshField(json, md, "removed_component_triangles", Number(repair.RemovedComponentTriangleCount));
            AppendMeshField(json, md, "removed_component_area", Real(repair.RemovedComponentArea));
            json += "}";
            md += "\n";
        }
        void AppendSimplify(const CookAssetReportRow& row, C::AnsiString& json, C::AnsiString& md)
        {
            json += ",\"simplify\":";
            if (row.Kind != "model" || row.bSkipped || !row.bHasMeshSimplify)
            {
                json += "null";
                return;
            }
            const auto& simplify = row.MeshSimplify;
            md += "  - simplify: ";
            AppendMeshTopology(simplify.Input, simplify.Output, json, md);
            AppendMeshField(json, md, "target_triangles", Number(simplify.TargetTriangleCount));
            AppendMeshField(json, md, "reached_target", simplify.ReachedTarget() ? "true" : "false");
            AppendMeshField(json, md, "error_relative", Real(simplify.ErrorRelative));
            AppendMeshField(json, md, "error_absolute", Real(simplify.ErrorAbsolute));
            AppendMeshField(json, md, "max_normal_angle_degrees", Real(simplify.MaxNormalAngleDegrees));
            AppendMeshField(json, md, "max_uv_distance", Real(simplify.MaxTexCoordDistance));
            AppendMeshField(json, md, "crack", simplify.HasCrack() ? "true" : "false");
            AppendMeshField(json, md, "milliseconds", Number(simplify.Milliseconds));
            json += "}";
            md += "\n";
        }
        bool AppendCollision(const CookAssetReportRow& row, C::AnsiString& json, C::AnsiString& md)
        {
            json += ",\"collision\":";
            if (row.Kind != "model" || row.bSkipped || !row.bHasCollision)
            {
                json += "null";
                return true;
            }
            const auto& collision = row.Collision;
            const C::AnsiString mode = GetCollisionImportModeName(collision.Mode);
            json += "{\"mode\":" + Quote(mode);
            md += "  - collision: mode=" + mode;
            AppendMeshField(json, md, "shape_count", Number(collision.Shapes.size()));
            json += ",\"shapes\":[";
            C::AnsiString vertices, planes, dimensions;
            for (size_t i = 0; i < collision.Shapes.size(); ++i)
            {
                const auto& shape = collision.Shapes[i];
                const C::AnsiString kind = GetCollisionShapeKindName(shape.Kind);
                const auto& d = shape.Dimensions;
                const auto values = Real(d.x) + "," + Real(d.y) + "," + Real(d.z);
                const auto vertexCount = Number(shape.ConvexVertexCount);
                const auto planeCount = Number(shape.ConvexPlaneCount);
                uint8_t bytes[Core::Asset::CookedCollisionFormatV0::MaxJointNameBytes];
                const C::Span<const C::String::value_type> name{shape.JointName.data(), shape.JointName.size()};
                const auto encoded = Core::Asset::EncodeSkeletalWireName(2, name, bytes);
                if (!encoded.Succeeded())
                {
                    return false;
                }
                const C::AnsiString joint(C::AnsiStringView(reinterpret_cast<const char*>(bytes), encoded.ByteCount));
                if (i)
                {
                    json += ",";
                    vertices += ",";
                    planes += ",";
                    dimensions += "; ";
                }
                json += "{\"kind\":" + Quote(kind) + ",\"dimensions\":[" + values +
                        "],\"convex_vertices\":" + vertexCount + ",\"convex_planes\":" + planeCount +
                        ",\"joint\":" + Quote(joint) + "}";
                vertices += vertexCount;
                planes += planeCount;
                dimensions += kind + "(" + values + ")";
            }
            json += "]";
            if (collision.Mode == Core::AssetImport::CollisionImportMode::TriangleMesh)
            {
                const auto& mesh = collision.TriangleMesh;
                json += ",\"triangle_mesh\":{\"input_triangles\":" + Number(mesh.InputTriangleCount) +
                        ",\"triangles\":" + Number(mesh.TriangleCount) + ",\"vertices\":" + Number(mesh.VertexCount) +
                        ",\"chunks\":" + Number(mesh.ChunkCount) + ",\"nodes\":" + Number(mesh.NodeCount) +
                        ",\"max_tree_depth\":" + Number(mesh.MaxTreeDepth) + ",\"step\":" + Real(mesh.Step) +
                        ",\"degenerate_triangles\":" + Number(mesh.DegenerateTriangleCount) +
                        ",\"duplicate_triangles\":" + Number(mesh.DuplicateTriangleCount) +
                        ",\"boundary_edges\":" + Number(mesh.BoundaryEdgeCount) +
                        ",\"ambiguous_edges\":" + Number(mesh.AmbiguousEdgeCount) +
                        ",\"surfaces\":" + Number(collision.SurfaceCount) + "}";
            }
            AppendMeshField(json, md, "solid_volume", Real(collision.SolidVolume));
            AppendMeshField(json, md, "shape_volume", Real(collision.ShapeVolume));
            AppendMeshField(json, md, "volume_ratio", Real(collision.VolumeRatio));
            AppendMeshField(json, md, "hull_volume_retained", Real(collision.HullVolumeRetained));
            AppendMeshField(json, md, "milliseconds", Number(collision.Milliseconds));
            json += "}";
            md += ", convex_vertices=[" + vertices + "], convex_planes=[" + planes + "], dimensions=" + dimensions + "\n";
            return true;
        }
        void AppendAudio(const CookAssetReportRow& row, C::AnsiString& json, C::AnsiString& md)
        {
            json += ",\"audio\":";
            if (row.Kind != "audio" || !row.Metrics.Audio.bAnalyzed)
            {
                json += "null";
                return;
            }
            const auto& audio = row.Metrics.Audio.Measurement;
            const auto duration = Real(audio.DurationSeconds);
            const auto peak = audio.bHasPeak ? Real(audio.PeakDbfs) : C::AnsiString("null");
            const auto lufs = audio.bHasLoudness ? Real(audio.IntegratedLufs) : C::AnsiString("null");
            const auto clipped = row.bHasAudioDiagnostics ? Number(row.ClippedSamples) : C::AnsiString("null");
            const auto trimmed = row.bHasAudioDiagnostics ? Number(row.TrimmedFrames) : C::AnsiString("null");
            const auto seam = audio.bHasSeam ? Real(audio.SeamDifferenceRms) : C::AnsiString("null");
            json += "{\"duration_s\":" + duration + ",\"peak_dbfs\":" + peak + ",\"lufs\":" + lufs +
                    ",\"clipped_samples\":" + clipped + ",\"trimmed_frames\":" + trimmed +
                    ",\"seam_diff_rms\":" + seam + "}";
            md += "  - audio: duration_s=" + duration + ", peak_dbfs=" + peak + ", lufs=" + lufs +
                  ", clipped_samples=" + clipped + ", trimmed_frames=" + trimmed + ", seam_diff_rms=" + seam + "\n";
        }
        uint32_t Exceeded(const CookAssetMetrics& m, const CookAssetBudget& b)
        {
            return uint32_t(m.Triangles > b.MaxTriangles) + uint32_t(m.Joints > b.MaxJoints) +
                   uint32_t(m.TextureBytes > b.MaxTextureBytes) + uint32_t(m.CookedBytes > b.MaxCookedBytes);
        }
    } // namespace
    bool MergeCookOutputMetrics(CookAssetMetrics& total, const CookAssetMetrics& value)
    {
        auto candidate = total;
        if (!Add(candidate.Triangles, value.Triangles) || !Add(candidate.TextureBytes, value.TextureBytes) ||
            !Add(candidate.CookedBytes, value.CookedBytes))
        {
            return false;
        }
        candidate.Joints = std::max(candidate.Joints, value.Joints);
        if (value.Audio.bAnalyzed)
        {
            candidate.Audio = value.Audio;
        }
        if (value.Anomalies.bAnalyzed)
        {
            if (!candidate.Anomalies.bAnalyzed)
            {
                candidate.Anomalies = value.Anomalies;
            }
            else
            {
                auto& geometry = candidate.Anomalies.Geometry;
                const auto& incoming = value.Anomalies.Geometry;
                if (!Add(geometry.VertexCount, incoming.VertexCount) ||
                    !Add(geometry.TriangleCount, incoming.TriangleCount) ||
                    !Add(geometry.InvalidNormalVertices, incoming.InvalidNormalVertices) ||
                    !Add(geometry.ZeroAreaTriangles, incoming.ZeroAreaTriangles) ||
                    !Add(geometry.UvOutOfRangeVertices, incoming.UvOutOfRangeVertices) ||
                    !Add(geometry.UvCoveredTexels, incoming.UvCoveredTexels) ||
                    !Add(geometry.UvOverlappedTexels, incoming.UvOverlappedTexels) ||
                    !Add(geometry.WeightSumOffVertices, incoming.WeightSumOffVertices) ||
                    !Add(geometry.ZeroInfluenceVertices, incoming.ZeroInfluenceVertices))
                {
                    return false;
                }
                geometry.UvOverlapRatio = geometry.UvCoveredTexels == 0
                                              ? 0
                                              : double(geometry.UvOverlappedTexels) / double(geometry.UvCoveredTexels);
                geometry.MaxWeightQuantizationError =
                    std::max(geometry.MaxWeightQuantizationError, incoming.MaxWeightQuantizationError);
                geometry.bHasTexCoords |= incoming.bHasTexCoords;
                geometry.bHasInfluences |= incoming.bHasInfluences;
                auto& textures = candidate.Anomalies.ReferencedTextures;
                textures.insert(textures.end(), value.Anomalies.ReferencedTextures.begin(),
                                value.Anomalies.ReferencedTextures.end());
                std::sort(textures.begin(), textures.end());
                textures.erase(std::unique(textures.begin(), textures.end()), textures.end());
            }
        }
        total = candidate;
        return true;
    }
    bool CheckCookBatchBudgets(CookBatchReport& report, const CookAssetBudget& budget)
    {
        report.Totals = {};
        report.BudgetErrors = 0;
        for (const auto& row : report.Assets)
        {
            const auto& m = row.Metrics;
            if (!Add(report.Totals.Triangles, m.Triangles) || !Add(report.Totals.Joints, m.Joints) ||
                !Add(report.Totals.TextureBytes, m.TextureBytes) || !Add(report.Totals.CookedBytes, m.CookedBytes))
            {
                return false;
            }
            report.BudgetErrors += Exceeded(m, row.Budget);
        }
        report.BudgetErrors += Exceeded(report.Totals, budget);
        return report.BudgetErrors == 0 || report.bWarnBudget;
    }
    bool WriteCookBatchReport(CookBatchReport& report, C::AnsiString& error)
    {
        if (!report.bEnabled)
        {
            return true;
        }
        uint64_t skipped = 0, cooked = 0;
        for (const auto& a : report.Assets)
        {
            skipped += a.bProcessed && a.bSkipped;
            cooked += a.bProcessed && !a.bSkipped;
        }
        C::AnsiString json = "{\"version\":1,\"summary\":{\"cooked\":" + Number(cooked) +
                             ",\"skipped\":" + Number(skipped) + ",\"failed\":" + Number(report.bFailed) +
                             ",\"budget_errors\":" + Number(report.BudgetErrors) +
                             "},\"error\":" + Quote(report.Error) + ",\"assets\":[";
        C::AnsiString md = "# Cook report\n\n予算超過: " + Number(report.BudgetErrors) + "\n\n" + report.Error + "\n\n";
        for (size_t i = 0; i < report.Assets.size(); ++i)
        {
            const auto& a = report.Assets[i];
            const auto& m = a.Metrics;
            if (i)
            {
                json += ",";
            }
            json += "{\"logical_path\":" + Quote(a.LogicalPath) + ",\"kind\":" + Quote(a.Kind) + ",\"status\":\"" +
                    (!a.bProcessed ? C::AnsiString("not_completed")
                                   : (a.bSkipped ? C::AnsiString("skipped") : C::AnsiString("cooked"))) +
                    "\",\"source_bytes\":" + Number(a.SourceBytes) + ",\"cooked_bytes\":" + Number(m.CookedBytes) +
                    ",\"stats\":{\"triangles\":" + Number(m.Triangles) + ",\"joints\":" + Number(m.Joints) +
                    ",\"texture_bytes\":" + Number(m.TextureBytes) +
                    "},\"budget\":{\"ok\":" + (Exceeded(m, a.Budget) ? C::AnsiString("false") : C::AnsiString("true")) +
                    ",\"max_triangles\":" + Limit(a.Budget.MaxTriangles) +
                    ",\"max_joints\":" + Limit(a.Budget.MaxJoints) +
                    ",\"max_texture_bytes\":" + Limit(a.Budget.MaxTextureBytes) +
                    ",\"max_cooked_bytes\":" + Limit(a.Budget.MaxCookedBytes) + "}";
            md += "- " + a.LogicalPath + ": " +
                  (!a.bProcessed ? C::AnsiString("not_completed")
                                 : (a.bSkipped ? C::AnsiString("skipped") : C::AnsiString("cooked"))) +
                  ", triangles=" + Number(m.Triangles) + ", joints=" + Number(m.Joints) +
                  ", texture_bytes=" + Number(m.TextureBytes) + ", cooked_bytes=" + Number(m.CookedBytes) + "\n";
            AppendAnomalies(a, json, md);
            AppendRepair(a, json, md);
            AppendSimplify(a, json, md);
            if (!AppendCollision(a, json, md))
            {
                error = "cook_report: 衝突形状の関節名を UTF-8 に変換できません";
                return false;
            }
            AppendAudio(a, json, md);
            const C::AnsiString present = a.bProvenancePresent ? "true" : "false";
            const C::AnsiString stale = !a.bProvenanceChecked ? "null" : (a.bProvenanceStale ? "true" : "false");
            json += ",\"provenance\":{\"present\":" + present + ",\"stale\":" + stale + "}";
            md += "  - provenance: present=" + present + ", stale=" + stale + "\n";
            json += "}";
        }
        json += "],\"totals\":{\"triangles\":" + Number(report.Totals.Triangles) +
                ",\"joints\":" + Number(report.Totals.Joints) +
                ",\"texture_bytes\":" + Number(report.Totals.TextureBytes) +
                ",\"cooked_bytes\":" + Number(report.Totals.CookedBytes) + "}}\n";
        if (report.Generators.size() != 0)
        {
            json.pop_back();
            json.pop_back();
            json += ",\"generators\":[";
            md += "\n## Generators\n\n";
            for (size_t i = 0; i < report.Generators.size(); ++i)
            {
                const auto& generator = report.Generators[i];
                if (i)
                {
                    json += ",";
                }
                json += "{\"name\":" + Quote(generator.Name) + ",\"status\":" + Quote(generator.Status) + "}";
                md += "- " + generator.Name + ": " + generator.Status + "\n";
            }
            json += "]}\n";
        }
        // 既存reportを置換しない。nativeの排他的な新規directory/fileだけを作る。
#if defined(_WIN32)
        namespace N = Detail::ManagedStoreNative;
        namespace T = Detail::ManagedTransaction;
        N::Identity parent, reports, run;
        if (!N::Directory(report.RuntimeRoot.parent_path(), parent, error))
        {
            return false;
        }
        auto reportLeaf = report.RuntimeRoot.filename();
        reportLeaf += L".reports";
        const auto reportPath = report.RuntimeRoot.parent_path() / reportLeaf;
        std::error_code ec;
        const bool present = std::filesystem::exists(reportPath, ec);
        if (ec)
        {
            error = "cook_report: directory observation failed";
            return false;
        }
        if (present)
        {
            if (!N::Directory(reportPath, reports, error) || !N::Direct(parent, reports))
            {
                return false;
            }
        }
        else if (!T::NewDirectory(parent, reportLeaf, reports, error))
        {
            return false;
        }
        C::AnsiString token;
        if (!T::Token(token, error) || !T::NewDirectory(reports, T::Leaf(token), run, error))
        {
            return false;
        }
        T::File jsonFile, mdFile;
        if (!T::NewFile(run, L"cook_report.json", T::BytesOf(json), jsonFile, error) ||
            !T::NewFile(run, L"cook_report.md", T::BytesOf(md), mdFile, error))
        {
            return false;
        }
        report.ReportDirectory = reportPath / T::Leaf(token);
#else
        error = "cook_report: native publication requires Windows";
        return false;
#endif
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
