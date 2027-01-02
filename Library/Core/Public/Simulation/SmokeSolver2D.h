#pragma once

/**
 * @file SmokeSolver2D.h
 * @brief CPU で煙を単調な 3 次補間で移流し、流れに乗る点を更新する。
 */

#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace NorvesLib::Thread
{
    class JobSystem;
}

namespace NorvesLib::Core::Simulation
{
    enum class SmokeBoundaryType : uint8_t
    {
        Open,
        Wall
    };

    struct SmokeBoundaries2D
    {
        SmokeBoundaryType Left = SmokeBoundaryType::Open;
        SmokeBoundaryType Right = SmokeBoundaryType::Open;
        SmokeBoundaryType Bottom = SmokeBoundaryType::Open;
        SmokeBoundaryType Top = SmokeBoundaryType::Open;
    };

    /// 既定の数値は仮の値。力と減衰の係数は 0 で無効になる。
    struct SmokeConfig2D
    {
        double CellSize = 0.01;                // 升目の一辺（m）
        double BuoyancyPerTemperature = 1.0;   // 温度差 1 あたりの上向き加速度（m/s²）。負なら下向き。
        double WeightPerDensity = 0.0;         // 密度 1 あたりの下向き加速度（m/s²）。負なら上向き。
        double VorticityConfinement = 0.0;     // 渦を強める係数（無次元）
        double TurbulenceStrength = 0.0;       // 乱れの加速度（m/s²）
        double TurbulenceScale = 0.1;          // 乱れの格子幅（m）
        double TurbulenceRate = 1.0;           // 模様の変化率（1/s）
        uint32_t TurbulenceSeed = 0;
        double DensityDissipation = 0.0;       // 指数減衰の係数（1/s）
        double TemperatureDissipation = 0.0;
        double VelocityDissipation = 0.0;
        SmokeBoundaries2D Boundaries;
        double CflNumber = 1.0;                // 1 歩で進める升目の数
        double MaxTimeStep = 1.0 / 60.0;       // 秒
        double PressureTolerance = 1.0e-5;     // 1 歩の体積変化率の上限
        uint32_t MaxPressureIterations = 4096;
        int RowsPerBand = 8;
        Thread::JobSystem* Jobs = nullptr;     // 呼び出し側が所有する。指定がなければ直列。
    };

    /// 左下を原点とし、右を +X、上を +Y とする円形の源。既定の数値は仮の値。
    struct SmokeSource2D
    {
        double CenterX = 0.0;         // m
        double CenterY = 0.0;
        double Radius = 0.1;          // m
        double EdgeSoftness = 0.0;    // 半径のうち縁で弱める割合
        double DensityRate = 0.0;     // 1/s
        double TemperatureRate = 0.0;
        double VelocityX = 0.0;       // 目標の速度（m/s）
        double VelocityY = 0.0;
        double VelocityRate = 0.0;    // 目標に近づける速さ（1/s）
        double NoiseAmount = 0.0;     // 密度と温度のゆらぎの割合
        double NoiseScale = 0.1;      // m
        double NoiseRate = 1.0;       // 1/s
        uint32_t NoiseSeed = 0;
        double StartTime = 0.0;       // 初期化からの秒数
        double EndTime = std::numeric_limits<double>::infinity();
    };

    struct SmokePoint2D
    {
        double X = 0.0;
        double Y = 0.0;
    };

    enum class SmokeResult2D : uint8_t
    {
        Success,
        NotInitialized,
        InvalidDimensions,
        CellCountOverflow,
        InvalidConfig,
        InvalidSource,
        InvalidTracer,
        AllocationFailed,
        InvalidTimeStep,
        PressureNotConverged,
        NumericalFailure
    };

    struct SmokeStepResult2D
    {
        SmokeResult2D Result = SmokeResult2D::Success;
        double TimeStep = 0.0;          // 実際に進めた秒数
        double MaxSpeed = 0.0;          // 刻みを決めた更新前の最大速度（m/s）
        uint32_t PressureIterations = 0;
        double MaxDivergence = 0.0;     // 圧力補正後の最大の体積変化率（無次元）
    };

    /// 失敗時は直前の状態を保つ。配列は次に更新が成功するまで借りられる。
    class SmokeSolver2D final
    {
    public:
        SmokeSolver2D() = default;
        SmokeSolver2D(const SmokeSolver2D&) = delete;
        SmokeSolver2D& operator=(const SmokeSolver2D&) = delete;

        /// 格子と時刻を 0 に戻し、源と運ぶ点を空にする。
        [[nodiscard]] SmokeResult2D Initialize(size_t width, size_t height, const SmokeConfig2D& config = {}) noexcept;
        [[nodiscard]] SmokeResult2D SetSources(Container::Span<const SmokeSource2D> sources) noexcept;
        [[nodiscard]] SmokeResult2D SetTracers(Container::Span<const SmokePoint2D> tracers) noexcept;
        [[nodiscard]] SmokeStepResult2D Step(double maxTimeStep) noexcept;

        /// 密度と周囲からの温度差は升目の中心の値。添字は y * Width + x。
        Container::Span<const double> GetDensity() const noexcept
        {
            return m_Current.Density;
        }

        Container::Span<const double> GetTemperature() const noexcept
        {
            return m_Current.Temperature;
        }

        Container::Span<const SmokePoint2D> GetTracers() const noexcept
        {
            return m_Current.Tracers;
        }

        /// 升目の中心の速度（m/s）。格子の外では両成分とも 0。
        SmokePoint2D GetVelocity(size_t x, size_t y) const noexcept;

        double GetElapsedTime() const noexcept
        {
            return m_ElapsedTime;
        }

        size_t GetWidth() const noexcept
        {
            return m_Width;
        }

        size_t GetHeight() const noexcept
        {
            return m_Height;
        }

    private:
        using Field = Container::VariableArray<double>;

        struct State
        {
            Field Density;
            Field Temperature;
            Field U;
            Field V;
            Field Pressure;
            Container::VariableArray<SmokePoint2D> Tracers;
        };

        struct Workspace
        {
            Field Curl;
            Field Potential;
            Field ForceX;
            Field ForceY;
            Field Divergence;
            Field InverseDegree;
            Field RowMax;
            Container::VariableArray<uint8_t> BandSucceeded;
        };

        template<typename Process>
        bool ForRows(size_t height, const Process& process);
        bool MeasureSpeed(double& speed);
        bool MoveTracers(double dt) noexcept;
        bool Advect(const Field& input, Field& output, size_t width, size_t height, double dt, double decay);
        bool ApplySources(double endTime);
        bool ApplyForces(double dt);
        SmokeResult2D Project(SmokeStepResult2D& step);

        size_t m_Width = 0;
        size_t m_Height = 0;
        SmokeConfig2D m_Config;
        double m_ElapsedTime = 0.0;
        Container::VariableArray<SmokeSource2D> m_Sources;
        State m_Current;
        State m_Next;
        Workspace m_Work;
    };
}
