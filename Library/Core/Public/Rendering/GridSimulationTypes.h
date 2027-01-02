#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Text/IdentityPool.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    inline constexpr uint32_t GridSimulationMaxDomains = 16u;
    inline constexpr uint32_t GridSimulationMaxGridsPerDomain = 16u;
    inline constexpr uint32_t GridSimulationMaxStagesPerDomain = 32u;
    inline constexpr uint32_t GridSimulationMaxStageReads = 8u;
    inline constexpr uint32_t GridSimulationMaxStageWrites = 4u;
    inline constexpr uint32_t GridSimulationMaxStageIterations = 256u;
    inline constexpr uint32_t GridSimulationMaxStageConstantBytes = 256u;
    inline constexpr uint32_t GridSimulationMaxInputs = 256u;
    inline constexpr uint32_t GridSimulationMinResolution = 8u;
    inline constexpr uint32_t GridSimulationMaxResolution = 4096u;
    // Vulkan はどの装置でも 1 辺 256 升までの 3 次元画像に対応する。
    inline constexpr uint32_t GridSimulationMaxResolution3D = 256u;
    inline constexpr uint32_t GridSimulationMaxDownsampleShift = 3u;
    inline constexpr uint32_t GridSimulationParamCount = 16u;
    inline constexpr uint32_t GridSimulationGroupSize = 8u;
    inline constexpr uint32_t GridSimulationGroupSize3D = 4u;
    inline constexpr uint32_t GridSimulationMaxStepsPerFrame = 16u;

    enum class GridSimulationFormat : uint8_t
    {
        R16F,
        RG16F,
        RGBA16F,
        R32F,
        RGBA32F
    };

    // 画像の x、y、z は世界の X、Z、Y に対応する。2 次元では X と Z だけを使う。
    enum class GridSimulationDimension : uint8_t
    {
        Grid2D,
        Grid3D
    };

    struct GridSimulationGridDesc
    {
        Identity Name;
        GridSimulationFormat Format = GridSimulationFormat::RGBA16F;
        // 領域の各軸の升目数を 2^DownsampleShift で割る。
        uint32_t DownsampleShift = 0u;
        // 直前の書き込み結果も外から読めるように残す。
        bool bKeepPrevious = false;
        float InitialValue[4] = {};
        float BoundaryValue[4] = {};
        GridSimulationDimension Dimension = GridSimulationDimension::Grid2D;
    };

    enum class GridSimulationBufferSelect : uint8_t
    {
        Current,
        Previous
    };

    struct GridSimulationStageRead
    {
        Identity Grid;
        GridSimulationBufferSelect Buffer = GridSimulationBufferSelect::Current;
    };

    struct GridSimulationStageDesc
    {
        Identity Name;
        Container::String ShaderPath; // Assets/Shaders から計算シェーダーへの相対パス
        Container::VariableArray<GridSimulationStageRead> Reads;
        Container::VariableArray<Identity> Writes;
        uint32_t Iterations = 1u; // 1 刻みの中でこの段を続けて実行する回数
        Container::VariableArray<uint8_t> Constants; // 段ごとの定数を表す std140 のバイト列
    };

    struct GridSimulationSettings
    {
        bool bEnabled = true;
        float FixedStepSeconds = 1.0f / 60.0f;
        uint32_t MaxStepsPerFrame = 2u; // 0 なら窓の移動だけを行う。
        float TimeScale = 1.0f;
        // 最も細かい升目で数えた初期化のしきい値。0 なら窓の各軸の長さだけで判定する。
        uint32_t WindowJumpCells = 0u;
        float Params[GridSimulationParamCount] = {};
    };

    /** @brief 幅、高さ、奥行き、升目の大きさは領域の最も細かい格子を基準にする。 */
    struct GridSimulationDomainDesc
    {
        Identity Name;
        uint32_t Width = 256u;
        uint32_t Height = 256u;
        float CellSizeMeters = 0.25f;
        bool bWorldWindow = true; // false なら窓の原点を世界の原点に固定する。
        uint32_t MaxInputs = 64u;
        // 窓の処理を含め、この領域が 1 フレームに記録する dispatch の上限。既定値は仮の値。
        uint32_t MaxDispatchesPerFrame = 1024u;
        GridSimulationSettings DefaultSettings;
        Container::VariableArray<GridSimulationGridDesc> Grids;
        Container::VariableArray<GridSimulationStageDesc> Stages;
        uint32_t Depth = 1u; // Y 方向の升目数。3 次元の格子がない領域では 1。
        /** @brief true なら主カメラの更新時に、そのフレームに SetDomainInput を呼んでいない領域は停止中でも登録を外す。 */
        bool bRequireInputEachUpdate = false;
    };

    /** @brief 入力 1 件は std430 の vec4 4 個分。各成分の意味は段ごとに決める。 */
    struct GridSimulationInput
    {
        float Data[16] = {};
    };
    static_assert(sizeof(GridSimulationInput) == 64);

    struct GridSimulationFrameInput
    {
        Identity Domain;
        bool bOverrideSettings = false; // false なら領域の DefaultSettings を使う。
        GridSimulationSettings Settings;
        bool bHasCenter = false; // false なら主カメラの位置を中心にする。
        double CenterXMeters = 0.0;
        double CenterZMeters = 0.0;
        bool bReset = false;
        Container::VariableArray<GridSimulationInput> Inputs;
        double CenterYMeters = 0.0; // 3 次元の格子がある領域だけで使う。
    };

    /** @brief 各段の set 0 / binding 0 に渡す std140 定数。移動量と解像度は書き先の格子を基準にする。 */
    struct alignas(16) GridSimulationStageHeader
    {
        int32_t Shift[2] = {};
        uint32_t Resolution[2] = {};
        float OriginXZ[2] = {};
        float CellSizeMeters = 0.0f;
        float StepSeconds = 0.0f;
        uint32_t StepIndex = 0u;
        uint32_t IterationIndex = 0u;
        uint32_t InputCount = 0u;
        uint32_t bReset = 0u;
        float TimeSeconds = 0.0f; // この刻みの終わりの時刻。初期化時に 0 に戻す。
        float Alpha = 0.0f;
        uint32_t StepCount = 0u;
        uint32_t Padding = 0u;
        float Params[GridSimulationParamCount] = {}; // GLSL では vec4 4 個にまとめる。
        int32_t ShiftY = 0;
        uint32_t ResolutionY = 1u;
        float OriginY = 0.0f; // 窓の原点の世界 Y 座標（m）
        uint32_t Padding1 = 0u;
    };
    static_assert(alignof(GridSimulationStageHeader) == 16);
    static_assert(sizeof(GridSimulationStageHeader) == 144);
    static_assert(offsetof(GridSimulationStageHeader, Shift) == 0);
    static_assert(offsetof(GridSimulationStageHeader, Resolution) == 8);
    static_assert(offsetof(GridSimulationStageHeader, OriginXZ) == 16);
    static_assert(offsetof(GridSimulationStageHeader, CellSizeMeters) == 24);
    static_assert(offsetof(GridSimulationStageHeader, StepSeconds) == 28);
    static_assert(offsetof(GridSimulationStageHeader, StepIndex) == 32);
    static_assert(offsetof(GridSimulationStageHeader, IterationIndex) == 36);
    static_assert(offsetof(GridSimulationStageHeader, InputCount) == 40);
    static_assert(offsetof(GridSimulationStageHeader, bReset) == 44);
    static_assert(offsetof(GridSimulationStageHeader, TimeSeconds) == 48);
    static_assert(offsetof(GridSimulationStageHeader, Alpha) == 52);
    static_assert(offsetof(GridSimulationStageHeader, StepCount) == 56);
    static_assert(offsetof(GridSimulationStageHeader, Padding) == 60);
    static_assert(offsetof(GridSimulationStageHeader, Params) == 64);
    static_assert(offsetof(GridSimulationStageHeader, ShiftY) == 128);
    static_assert(offsetof(GridSimulationStageHeader, ResolutionY) == 132);
    static_assert(offsetof(GridSimulationStageHeader, OriginY) == 136);
    static_assert(offsetof(GridSimulationStageHeader, Padding1) == 140);

    /** @brief 窓の移動と初期化に使う set 0 / binding 2 の std140 定数。 */
    struct alignas(16) GridSimulationWindowConstants
    {
        int32_t Shift[2] = {};
        uint32_t Resolution[2] = {};
        float InitialValue[4] = {};
        float BoundaryValue[4] = {};
        uint32_t bReset = 0u;
        int32_t ShiftY = 0;
        uint32_t ResolutionY = 1u;
        uint32_t Padding = 0u;
    };
    static_assert(alignof(GridSimulationWindowConstants) == 16);
    static_assert(sizeof(GridSimulationWindowConstants) == 64);
    static_assert(offsetof(GridSimulationWindowConstants, Shift) == 0);
    static_assert(offsetof(GridSimulationWindowConstants, Resolution) == 8);
    static_assert(offsetof(GridSimulationWindowConstants, InitialValue) == 16);
    static_assert(offsetof(GridSimulationWindowConstants, BoundaryValue) == 32);
    static_assert(offsetof(GridSimulationWindowConstants, bReset) == 48);
    static_assert(offsetof(GridSimulationWindowConstants, ShiftY) == 52);
    static_assert(offsetof(GridSimulationWindowConstants, ResolutionY) == 56);
    static_assert(offsetof(GridSimulationWindowConstants, Padding) == 60);

    /** @brief 領域を登録できない場合は最初の理由を outError に返す。 */
    bool ValidateGridSimulationDomain(const GridSimulationDomainDesc& desc, Container::String& outError);
    bool GridSimulationHas3DGrid(const GridSimulationDomainDesc& desc);
    bool GridSimulationGridHasTwoBuffers(const GridSimulationDomainDesc& desc, uint32_t gridIndex);
    /** @brief 1 刻みで実行する全段の繰り返し回数の合計を返す。 */
    uint32_t GetGridSimulationDispatchesPerStep(const GridSimulationDomainDesc& desc);
    /** @brief 窓を移すときの dispatch 数の上限。固定した窓では 0 を返す。 */
    uint32_t GetGridSimulationMoveDispatches(const GridSimulationDomainDesc& desc);
    /** @brief 全格子の画像を初期化するときの dispatch 数。 */
    uint32_t GetGridSimulationResetDispatches(const GridSimulationDomainDesc& desc);
    uint32_t GetGridSimulationGridWidth(const GridSimulationDomainDesc& desc, uint32_t gridIndex);
    uint32_t GetGridSimulationGridHeight(const GridSimulationDomainDesc& desc, uint32_t gridIndex);
    uint32_t GetGridSimulationGridDepth(const GridSimulationDomainDesc& desc, uint32_t gridIndex);
    /** @brief 形式、縮小率、次元が同じ格子は、最初の格子の作業画像を共有する。 */
    uint32_t GetGridSimulationWorkGrid(const GridSimulationDomainDesc& desc, uint32_t gridIndex);
    /** @brief 検査済みの領域が持つ画像の合計バイト数。装置ごとの余白は含めない。 */
    uint64_t GetGridSimulationMemoryBytes(const GridSimulationDomainDesc& desc);
    /** @brief すべての格子で X、Z の移動量が整数になる、最も細かい升目の最小個数。 */
    uint32_t GetGridSimulationSnapCells(const GridSimulationDomainDesc& desc);
    /** @brief 3 次元の格子で Y の移動量が整数になる、最も細かい升目の最小個数。3 次元の格子がなければ 1。 */
    uint32_t GetGridSimulationSnapCellsY(const GridSimulationDomainDesc& desc);
    int32_t FindGridSimulationGrid(const GridSimulationDomainDesc& desc, Identity name);
    int32_t FindGridSimulationStage(const GridSimulationDomainDesc& desc, Identity name);

    GridSimulationSettings SanitizeGridSimulationSettings(const GridSimulationSettings& settings);
    /** @brief 領域を初出順に並べ、同じ領域には最後の指定を使って出力を置き換える。 */
    uint32_t SanitizeGridSimulationFrameInputs(Container::Span<const GridSimulationFrameInput> inputs,
        Container::VariableArray<GridSimulationFrameInput>& out);

    struct GridSimulationClockResult
    {
        uint32_t StepCount = 0u;
        double RemainderSeconds = 0.0; // 1 刻み未満の持ち越し時間
        float Alpha = 0.0f; // 余りを 1 刻みの長さで割った補間係数（0 以上 1 未満）
        bool bDroppedTime = false;
    };

    /** @brief maxSteps を超える刻みを捨て、端数だけを次のフレームに持ち越す。 */
    GridSimulationClockResult AdvanceGridSimulationClock(double remainderSeconds, double deltaSeconds,
        const GridSimulationSettings& settings, uint32_t maxSteps);

    /** @brief 最も細かい升目で数えた、窓の各座標が最小になる角の位置。 */
    struct GridSimulationWindowOrigin
    {
        int64_t X = 0;
        int64_t Z = 0;
        bool bValid = false;
        int64_t Y = 0;
    };

    struct GridSimulationWindowResult
    {
        GridSimulationWindowOrigin Origin;
        int64_t ShiftX = 0; // 新しい原点から前の原点を引いた升目数。初期化時は全軸で 0。
        int64_t ShiftZ = 0;
        double OriginXMeters = 0.0;
        double OriginZMeters = 0.0;
        bool bReset = true;
        int64_t ShiftY = 0;
        double OriginYMeters = 0.0;
    };

    /** @brief 窓の原点を切り下げ、X と Z は snapCells、Y は snapCellsY の倍数にそろえる。 */
    GridSimulationWindowResult CalculateGridSimulationWindow(const GridSimulationWindowOrigin& previous,
        double centerXMeters, double centerZMeters, double cellSizeMeters,
        uint32_t width, uint32_t height, uint32_t snapCells, uint32_t jumpCells,
        double centerYMeters = 0.0, uint32_t depth = 1u, uint32_t snapCellsY = 1u);
} // 名前空間 NorvesLib::Core::Rendering
