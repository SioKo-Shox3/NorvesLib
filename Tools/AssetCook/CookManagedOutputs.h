#pragma once
// v1の書式を保ちつつ、v2の複数packageを同じtransactionへ集約する。
#include "CookManagedTransactionController.h"
#include "CookOutputPlan.h"
#include "SingleAssetCook.h"
#include "TextureAssetSetOutput.h"
#include "AssetCookOutput.h"
namespace NorvesLib::Tools::AssetCook::Detail::ManagedTransaction
{
    // 公開前のマニフェストから動画の metadata を引き継ぎ、状態ファイル用に要約値を記録する。
    inline bool PreserveStagedVideoMetadata(ByteView bytes, const Core::Asset::AssetManifest& fragment,
                                            CookOutputRecord& record, Text& error)
    {
        VideoManifestMetadata videos;
        if (!videos.Load(bytes, fragment, error))
        {
            return false;
        }
        for (auto& output : record.Outputs)
        {
            if (!videos.Preserve(output.Reference, error, true))
            {
                return false;
            }
            output.bHasFrameHashesDigest = videos.TryGetFrameHashesDigest(output.Reference, output.FrameHashesDigest);
        }
        return true;
    }

    inline bool SerializeManagedReferences(bool bLegacy,
                                           Core::Container::Span<const Core::Asset::AssetCookedReference> references,
                                           Text& out, Text& error)
    {
        if (bLegacy)
        {
            return Detail::SerializeLegacyTextureManifest(references, out, error);
        }
        std::string reason;
        if (!Detail::SerializeCookedManifestReferences(references, out, reason))
        {
            error = reason.c_str();
            return false;
        }
        return true;
    }
    inline bool InitializeCookReport(const CookManagedBootstrapRequest& request,
                                     Core::Container::Span<const CookPreparedPlan> plans, Text& error)
    {
        if (!request.Report)
        {
            return true;
        }
        if (request.Assets.size() != plans.size())
        {
            return Fail(error, "report_asset_count");
        }
        if (!request.Budgets.empty() && request.Budgets.size() != plans.size())
        {
            return Fail(error, "budget_count");
        }
        request.Report->Assets.clear();
        for (size_t i = 0; i < plans.size(); ++i)
        {
            CookAssetReportRow row;
            row.LogicalPath = plans[i].Context.Request.LogicalPath;
            row.Kind = plans[i].Context.Request.Kind;
            const auto& provenance = request.Assets[i].Provenance;
            row.bProvenancePresent = provenance.bPresent;
            row.bProvenanceStale = provenance.bStale;
            row.bProvenanceChecked = !provenance.SourceHashHex.empty();
            if (!request.Budgets.empty())
            {
                row.Budget = request.Budgets[i];
            }
            for (const auto& file : plans[i].Context.Dependencies.Files)
            {
                if (file.Role == CookDependencyRole::Source && file.bPresent)
                {
                    row.SourceBytes = file.Size;
                }
            }
            request.Report->Assets.push_back(std::move(row));
        }
        return true;
    }
    inline bool AddCookReportOutputs(const CookManagedBootstrapRequest& request, size_t index,
                                     Core::Container::Span<const CookRecordedOutput> outputs,
                                     const SingleAssetCookDiagnostics& diagnostics, Text& error)
    {
        if (!request.Report)
        {
            return true;
        }
        if (index >= request.Report->Assets.size() || index >= request.Assets.size())
        {
            return Fail(error, "report_index");
        }
        auto& row = request.Report->Assets[index];
        row.bProcessed = true;
        row.bHasMeshRepair = diagnostics.Skeletal.bMeshRepaired;
        row.MeshRepair = diagnostics.Skeletal.MeshRepair;
        row.bHasMeshSimplify = diagnostics.Skeletal.bMeshSimplified;
        row.MeshSimplify = diagnostics.Skeletal.MeshSimplify;
        row.bHasCollision = diagnostics.Skeletal.bHasCollision;
        row.Collision = diagnostics.Skeletal.Collision;
        if (diagnostics.Skeletal.bDecodeAttempted)
        {
            const auto policy = request.Assets[index].SkeletalDecode.InfluencePolicy;
            const auto& decoded = diagnostics.Skeletal.Report;
            if (policy == Core::Skeletal::SkeletalInfluencePolicy::Strict)
            {
                // Strict で成功した入力には縮約が必要な頂点がない。
                row.LostWeightSum = 0;
                row.LostWeightMax = 0;
                row.bHasLostWeights = true;
            }
            else if (policy == Core::Skeletal::SkeletalInfluencePolicy::ReduceToFour && decoded.bInfluenceScanComplete)
            {
                // 平均の分母には縮約しなかった頂点も含まれる。
                row.LostWeightSum = decoded.MeanDroppedWeight * static_cast<double>(decoded.ProcessedVertexCount);
                row.LostWeightMax = decoded.MaximumDroppedWeight;
                row.bHasLostWeights = true;
            }
        }
        if (diagnostics.Audio.bAvailable)
        {
            row.bHasAudioDiagnostics = true;
            row.ClippedSamples = diagnostics.Audio.ClippedSamples;
            row.TrimmedFrames = diagnostics.Audio.TrimmedFrames;
        }
        auto& metrics = row.Metrics;
        metrics = {};
        for (const auto& output : outputs)
        {
            if (!MergeCookOutputMetrics(metrics, output.Package.Metrics))
            {
                return Fail(error, "report_overflow");
            }
        }
        return true;
    }
    inline bool CheckManagedBudgets(const CookManagedBootstrapRequest& request, Text& error)
    {
        return !request.Report || CheckCookBatchBudgets(*request.Report, request.TotalBudget) ||
               Fail(error, "budget_exceeded");
    }
#if defined(_WIN32)
    inline const TreeNode* FindWorkPackage(Core::Container::Span<const TreeNode> tree, View path)
    {
        for (const auto& node : tree)
        {
            if (!node.bDirectory && View(node.Relative.data(), node.Relative.size()) == path)
            {
                return &node;
            }
        }
        return nullptr;
    }
    inline bool ValidateWorkOutputs(Core::Container::Span<const TreeNode> tree,
                                    Core::Container::Span<const CookRecordedOutput> outputs, View manifest, Text& error)
    {
        if (outputs.empty())
        {
            return Fail(error, "empty_work_outputs");
        }
        for (const auto& node : tree)
        {
            bool known = !node.bDirectory && View(node.Relative.data(), node.Relative.size()) == manifest;
            for (const auto& output : outputs)
            {
                const auto& path = output.Reference.CookedPackage;
                if (!node.bDirectory && path == node.Relative)
                {
                    known = true;
                }
                if (node.bDirectory && path.size() > node.Relative.size() && path[node.Relative.size()] == '/' &&
                    std::memcmp(path.data(), node.Relative.data(), node.Relative.size()) == 0)
                {
                    known = true;
                }
            }
            if (!known)
            {
                return Fail(error, "unexpected_work_entry");
            }
        }
        for (const auto& output : outputs)
        {
            const auto* node = FindWorkPackage(tree, output.Reference.CookedPackage);
            if (!node || node->Image.Size != output.Package.Size ||
                node->Image.ContentHash != output.Package.ContentHash)
            {
                return Fail(error, "staged_package_changed");
            }
        }
        return true;
    }
#endif
} // namespace NorvesLib::Tools::AssetCook::Detail::ManagedTransaction
