#pragma once

/**
 * @file ShallowWaterSolver.h
 * @brief CPU で浅水方程式を解き、格子の水深と流量を更新する。
 */

#include "Container/FixedArray.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Thread
{
    class JobSystem;
} // namespace NorvesLib::Thread

namespace NorvesLib::Core::Simulation
{
    /// 実数は全て有限の正の値とし、粗度係数だけは 0 も使える。帯の行数は 1 以上とする。
    struct ShallowWaterConfig
    {
        double CellSize = 0.5;     // 正方形の一辺（m）。流れを焼くときの格子幅に合わせた仮の値。
        double Gravity = 9.81;     // 重力加速度（m/s²）。地表の標準重力を小数第 2 位に丸めた値。
        double ManningN = 0.035;   // マニングの粗度係数。自然の川の代表値。0 で摩擦なし。
        double DryDepth = 1.0e-4;  // 乾湿を判定する水深（m）。仮に 0.1 mm 未満を乾いた升目とする。
        double CflNumber = 0.2;    // 範囲は (0, 0.25]。4 面からの流出を抑える上限の 8 割を仮の値とする。
        double MaxTimeStep = 0.1;  // 刻みの上限（秒）。流れが遅いときも 1 秒を少なくとも 10 分割する仮の値。
        int RowsPerBand = 8;       // 並列処理の帯の行数。等値面の計算と同じく仮に 8 行とする。
        Thread::JobSystem* Jobs = nullptr; // 呼び出し側が所有する。指定がなければ直列で計算する。
    };

    enum class ShallowWaterEdge : uint8_t
    {
        MinX,
        MaxX,
        MinZ,
        MaxZ
    };

    enum class ShallowWaterBoundaryType : uint8_t
    {
        Wall,
        Inflow,       // 区間全体に流入する流量（m³/s）。0 以上。
        FreeOutflow,  // 内側と同じ状態を外に置き、逆流する面だけ壁とする。
        LevelOutflow  // 流出先の水面の高さ（m）。底と同じ基準で測る。逆流は流入に数える。
    };

    /// 辺に沿った升目の範囲 [Begin, End)。X の両端では +Z、Z の両端では +X の順に 0 から数える。
    struct ShallowWaterBoundary
    {
        ShallowWaterEdge Edge = ShallowWaterEdge::MinX;
        size_t Begin = 0;
        size_t End = 0;
        ShallowWaterBoundaryType Type = ShallowWaterBoundaryType::Wall;
        double Value = 0.0; // 全種類で有限の値を指定する。壁と自由流出では値を使わない。
    };

    enum class ShallowWaterResult : uint8_t
    {
        Success,
        NotInitialized,
        InvalidDimensions,
        CellCountOverflow,
        InvalidConfig,
        InvalidGridSize,
        InvalidBedHeight,
        InvalidDepth,
        InvalidDischarge,
        InvalidBoundary,
        InvalidBoundaryRange,
        InvalidBoundaryValue,
        OverlappingBoundaries,
        AllocationFailed,
        InvalidTimeStep,
        NumericalFailure
    };

    /// 失敗した場合は Result に理由を返し、各計算値は 0 とする。
    struct ShallowWaterStepResult
    {
        ShallowWaterResult Result = ShallowWaterResult::Success;
        double TimeStep = 0.0;             // 実際に進めた時間（秒）
        double MaxSurfaceChangeRate = 0.0; // 全升目での |Δh| / Δt の最大値（m/s）
        double InflowVolume = 0.0;         // この歩で流入した水の量（m³）
        double OutflowVolume = 0.0;        // この歩で流出した水の量（m³）
    };

    /// 升目の中心の値を借りる。幅は X 方向、奥行きは Z 方向で、(x, z) の添字は z * Width + x。
    struct ShallowWaterGridView
    {
        Container::Span<const double> BedHeight; // 底の高さ（m）
        Container::Span<const double> Depth;     // 水深（m）。0 以上。
        Container::Span<const double> DischargeX; // 水深 × X 方向の流速（m²/s）
        Container::Span<const double> DischargeZ; // 水深 × Z 方向の流速（m²/s）
        Container::Span<const uint8_t> Obstacles; // 0 以外は遮る物。水深と両方向の流量を 0 にする。
    };

    struct ShallowWaterVelocity
    {
        double X = 0.0;
        double Z = 0.0;
    };

    /// 入力は格子と境界の配列に写す。失敗したときは設定、格子、境界をどれも変更しない。
    class ShallowWaterSolver final
    {
    public:
        ShallowWaterSolver() = default;
        ShallowWaterSolver(const ShallowWaterSolver&) = delete;
        ShallowWaterSolver& operator=(const ShallowWaterSolver&) = delete;

        /// 幅と奥行きは升目の数。初期値の各配列は Width × Height 個とし、空の項目は全て 0 にする。
        /// 初期化に成功すると全ての辺が壁になる。
        [[nodiscard]] ShallowWaterResult Initialize(size_t width, size_t height, const ShallowWaterConfig& config = {},
                                                    const ShallowWaterGridView& initial = {}) noexcept;

        /// 更新する項目だけ全升目の値を渡す。空の項目は元の値を使い、遮る物の印を最後に適用する。
        [[nodiscard]] ShallowWaterResult SetGrid(const ShallowWaterGridView& values) noexcept;

        /// 全区間を置き換える。同じ辺での重なりは認めず、指定のない範囲は壁とする。
        [[nodiscard]] ShallowWaterResult SetBoundaries(Container::Span<const ShallowWaterBoundary> boundaries) noexcept;

        /// 有限で正の上限（秒）を指定して 1 歩進める。失敗時は格子、経過時間、水の量を変えない。
        [[nodiscard]] ShallowWaterStepResult Step(double maxTimeStep) noexcept;

        /// 初期化に成功してから進めた時間の合計（秒）。
        double GetElapsedTime() const noexcept
        {
            return m_ElapsedTime;
        }

        /// 現在の水の量（m³）。乾いた升目に残った水も含む。
        double GetWaterVolume() const noexcept
        {
            return m_WaterVolume;
        }

        size_t GetWidth() const noexcept
        {
            return m_Width;
        }

        size_t GetHeight() const noexcept
        {
            return m_Height;
        }

        const ShallowWaterConfig& GetConfig() const noexcept
        {
            return m_Config;
        }

        /// 格子の配列は再初期化まで借りられる。値を更新すると読み取れる内容も変わる。
        ShallowWaterGridView GetGrid() const noexcept;

        /// 流速（m/s）を返す。乾いた升目、遮る物のある升目、格子の外では両成分とも 0。
        ShallowWaterVelocity GetVelocity(size_t x, size_t z) const noexcept;

        /// 指定した区間を辺ごとに Begin の昇順で返す。再初期化または境界の置き換えまで有効。
        Container::Span<const ShallowWaterBoundary> GetBoundaries() const noexcept
        {
            return m_Boundaries;
        }

    private:
        struct Grid
        {
            Container::VariableArray<double> BedHeight;
            Container::VariableArray<double> Depth;
            Container::VariableArray<double> DischargeX;
            Container::VariableArray<double> DischargeZ;
            Container::VariableArray<uint8_t> Obstacles;

            void Apply(const ShallowWaterGridView& values) noexcept;
        };

        struct Cell
        {
            double Depth;
            double DischargeX;
            double DischargeZ;
        };

        struct RowStats
        {
            double MaxWaveSpeed;
            double MaxDepthChange;
            double Volume;
            double InflowVolume;
            double OutflowVolume;
        };

        struct BoundaryFace
        {
            ShallowWaterBoundaryType Type = ShallowWaterBoundaryType::Wall;
            double InflowFlux = 0.0;   // 内向きを正とする単位幅の流量（m²/s）
            double OutsideDepth = 0.0; // 水位を指定した面の外側の水深（m）
        };

        using EdgeTable = Container::FixedArray<Container::VariableArray<BoundaryFace>, 4>;

        bool PrepareBoundaries(double& maxWaveSpeed) noexcept;
        bool MeasureWaveSpeeds(size_t zBegin, size_t zEnd) noexcept;
        bool UpdateRows(size_t zBegin, size_t zEnd, double timeStep) noexcept;
        void SwapRows(size_t zBegin, size_t zEnd) noexcept;

        size_t m_Width = 0;
        size_t m_Height = 0;
        ShallowWaterConfig m_Config;
        Grid m_Grid;
        Container::VariableArray<Cell> m_Next;
        Container::VariableArray<RowStats> m_Rows;
        Container::VariableArray<uint8_t> m_BandSucceeded; // 帯ごとに別のバイトに書く。
        double m_ElapsedTime = 0.0;
        double m_WaterVolume = 0.0;
        Container::VariableArray<ShallowWaterBoundary> m_Boundaries;
        EdgeTable m_EdgeFaces;
    };
} // namespace NorvesLib::Core::Simulation
