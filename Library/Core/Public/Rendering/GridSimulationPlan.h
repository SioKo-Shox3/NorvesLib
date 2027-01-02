#pragma once

#include "Rendering/GridSimulationTypes.h"

namespace NorvesLib::Core::Rendering
{
    enum class GridSimulationDispatchKind : uint8_t
    {
        Window,
        Stage
    };

    inline constexpr uint8_t GridSimulationWorkBuffer = 2u;

    struct GridSimulationBufferRef
    {
        uint8_t Grid = 0u;
        uint8_t Buffer = 0u; // 0 と 1 は格子の画像、2 は窓の移動用の作業画像。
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
        int32_t WindowShift[3] = {}; // 書き先の格子の升目で数えた X、Z、Y の移動量
        bool bWindowReset = false;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t Depth = 1u;
    };

    struct GridSimulationPlanInput
    {
        const GridSimulationDomainDesc* Domain = nullptr; // 検査済みの領域
        uint8_t CurrentBuffer[GridSimulationMaxGridsPerDomain] = {}; // 実行前の「今」の画像番号
        uint32_t StepCount = 0u;
        bool bReset = false;
        // 最も細かい升目で数えた窓の移動量。初期化時は全軸で無視する。
        int64_t ShiftX = 0;
        int64_t ShiftZ = 0;
        int64_t ShiftY = 0;
    };

    struct GridSimulationPlan
    {
        Container::VariableArray<GridSimulationDispatch> Dispatches;
        uint8_t CurrentBuffer[GridSimulationMaxGridsPerDomain] = {}; // 実行後の「今」の画像番号
        // 実行後、各画像の中身が新しい原点に対応するか。原点が動かなければ全画像が該当する。
        bool bAtNewOrigin[GridSimulationMaxGridsPerDomain][2] = {};
        bool bWritten[GridSimulationMaxGridsPerDomain][2] = {}; // このフレームに書き込んだ画像
    };

    /** @brief 窓が動かないフレームも移動分を確保し、残りの回数で実行できる刻み数の上限を返す。
     *  初期化のフレームは段を実行しないので、初期化の回数は差し引かない。
     */
    uint32_t GetGridSimulationStepLimit(const GridSimulationDomainDesc& desc, uint32_t maxStepsPerFrame);

    /** @brief 窓の処理と各刻みの段を実行順に並べる。入力が不正なら outPlan を空にして false を返す。 */
    bool BuildGridSimulationPlan(const GridSimulationPlanInput& input, GridSimulationPlan& outPlan);
} // 名前空間 NorvesLib::Core::Rendering
