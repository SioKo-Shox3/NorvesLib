#pragma once
// cook済みpackageから得る統計。予算はcook形式のハード上限とは別に扱う。
#include "AudioMeasure.h"
#include "CollisionCook.h"
#include "MeshProcessing.h"
#include "ModelAnalysis.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <filesystem>
#include <cstdint>
namespace NorvesLib::Tools::AssetCook
{
    struct CookModelAnomalies
    {
        bool bAnalyzed = false; // model・skeletal の payload を解析した。
        ModelAnalysisResult Geometry;
        // 材質が参照するテクスチャのうち、欠落を調べるものの論理パス（重複なし・辞書順）。
        // nvmesh v0 では出力に使った画像を除く。
        Core::Container::VariableArray<Core::Container::AnsiString> ReferencedTextures;
        bool bTextureReferencesKnown = false; // 参照が 0 件の場合と、参照を取得できなかった場合を区別する。
    };
    struct CookAudioMetrics
    {
        bool bAnalyzed = false;
        AudioMeasurement Measurement;
    };
    struct CookAssetMetrics
    {
        uint64_t Triangles = 0, Joints = 0, TextureBytes = 0, CookedBytes = 0;
        CookModelAnomalies Anomalies;
        CookAudioMetrics Audio;
    };
    struct CookAssetBudget
    {
        uint64_t MaxTriangles = UINT64_MAX, MaxJoints = UINT64_MAX;
        uint64_t MaxTextureBytes = UINT64_MAX, MaxCookedBytes = UINT64_MAX;
    };
    struct CookAssetReportRow
    {
        Core::Container::AnsiString LogicalPath, Kind;
        bool bSkipped = false, bProcessed = false;
        uint64_t SourceBytes = 0;
        CookAssetMetrics Metrics;
        CookAssetBudget Budget;
        Core::Container::VariableArray<Core::Container::AnsiString> MissingTextures;
        bool bMissingTexturesKnown = false; // 入力本体のサイズとハッシュが計画時と一致し、材質の参照を照合できた行だけ真。
        bool bHasLostWeights = false;       // cook 時だけ分かる。skipped・model の行は不明。
        double LostWeightSum = 0, LostWeightMax = 0;
        bool bHasMeshRepair = false; // cook 時だけ分かる。skipped の行と修復を頼んでいない行は不明。
        MeshRepairReport MeshRepair;
        bool bHasMeshSimplify = false;
        MeshSimplifyReport MeshSimplify;
        bool bHasCollision = false;
        CollisionCookReport Collision;
        bool bHasAudioDiagnostics = false; // 出力の PCM16 からは復元できない。
        uint64_t ClippedSamples = 0, TrimmedFrames = 0;
        bool bProvenancePresent = false, bProvenanceStale = false, bProvenanceChecked = false;
    };
    // generator 1 つの結果。Status は "ran"・"skipped"・"failed"・"not_run"(前の generator の失敗で走らなかった)のどれか。
    struct CookGeneratorReportRow
    {
        Core::Container::AnsiString Name, Status;
    };
    struct CookBatchReport
    {
        bool bEnabled = false, bWarnBudget = false;
        std::filesystem::path RuntimeRoot, ReportDirectory;
        Core::Container::VariableArray<CookAssetReportRow> Assets;
        Core::Container::VariableArray<CookGeneratorReportRow> Generators;
        CookAssetMetrics Totals;
        uint32_t BudgetErrors = 0;
        bool bFailed = false;
        Core::Container::AnsiString Error;
    };
    // 同一assetの複数roleではjointを重複加算しない。
    [[nodiscard]] bool MergeCookOutputMetrics(CookAssetMetrics& total, const CookAssetMetrics& value);
    [[nodiscard]] bool CheckCookBatchBudgets(CookBatchReport&, const CookAssetBudget& totalBudget);
    [[nodiscard]] bool WriteCookBatchReport(CookBatchReport&, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
