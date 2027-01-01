#pragma once

#include "Rendering/GridSimulationTypes.h"

namespace NorvesLib::Core::Rendering
{
    enum class GridSimulationDispatchKind : uint8_t
    {
        Window,
        Stage
    };

    struct GridSimulationBufferRef
    {
        uint8_t Grid = 0u;
        uint8_t Buffer = 0u; // 格子内の画像番号（0 または 1）
    };

    /** @brief 1 回の実行で読み書きする画像と、書き先の解像度。 */
    struct GridSimulationDispatch
    {
        GridSimulationDispatchKind Kind = GridSimulationDispatchKind::Stage;
        uint32_t StageIndex = 0u;
        uint32_t StepIndex = 0u; // このフレーム内の刻み番号
        uint32_t IterationIndex = 0u; // この刻みで同じ段を繰り返すときの番号
        uint32_t ReadCount = 0u;
        uint32_t WriteCount = 0u;
        // 窓の処理では先頭の 1 組だけを使う。初期化時は同じ画像を指定し、読み取りを省く。
        GridSimulationBufferRef Reads[GridSimulationMaxStageReads];
        GridSimulationBufferRef Writes[GridSimulationMaxStageWrites];
        int32_t WindowShift[2] = {}; // 書き先の格子の升目で数えた X、Z の移動量
        bool bWindowReset = false;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
    };

    struct GridSimulationPlanInput
    {
        const GridSimulationDomainDesc* Domain = nullptr; // 検査済みの領域
        uint8_t CurrentBuffer[GridSimulationMaxGridsPerDomain] = {}; // 実行前の「今」の画像番号
        uint32_t StepCount = 0u;
        bool bReset = false;
        // 最も細かい升目で数えた窓の移動量。初期化時は両軸とも無視する。
        int64_t ShiftX = 0;
        int64_t ShiftZ = 0;
    };

    struct GridSimulationPlan
    {
        Container::VariableArray<GridSimulationDispatch> Dispatches;
        uint8_t CurrentBuffer[GridSimulationMaxGridsPerDomain] = {}; // 実行後の「今」の画像番号
        // 実行後、各画像の中身が新しい原点に対応するか。原点が動かなければ全画像が該当する。
        bool bAtNewOrigin[GridSimulationMaxGridsPerDomain][2] = {};
        bool bWritten[GridSimulationMaxGridsPerDomain][2] = {}; // このフレームに書き込んだ画像
    };

    /** @brief 1 刻みで実行する全段の繰り返し回数の合計を返す。 */
    uint32_t GetGridSimulationDispatchesPerStep(const GridSimulationDomainDesc& desc);

    /** @brief 格子ごとに窓の処理を 2 回分確保し、残りの予算で実行できる刻み数の上限を返す。
     *  窓の予算が足りないときも 0 を返す。実際の窓の処理に必要な予算は呼び出し側で確保する。
     */
    uint32_t GetGridSimulationStepLimit(const GridSimulationDomainDesc& desc, uint32_t maxStepsPerFrame,
        uint32_t dispatchBudget);

    /** @brief 窓の処理と各刻みの段を実行順に並べる。入力が不正なら outPlan を空にして false を返す。 */
    bool BuildGridSimulationPlan(const GridSimulationPlanInput& input, GridSimulationPlan& outPlan);
} // 名前空間 NorvesLib::Core::Rendering
