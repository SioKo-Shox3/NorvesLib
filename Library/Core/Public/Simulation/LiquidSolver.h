#pragma once

/**
 * @file LiquidSolver.h
 * @brief 焼き付け用の液体の動きを、粒と格子を組み合わせる APIC 法で CPU 上で計算する。
 */

#include "Container/Span.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Thread
{
    class JobSystem;
}

namespace NorvesLib::Core::Simulation
{
    namespace LiquidDetail
    {
        struct LiquidSolverState;
    }

    /// 座標の単位はメートル、上向きは +Y。時間の単位は秒。
    struct LiquidVector3
    {
        double X = 0.0;
        double Y = 0.0;
        double Z = 0.0;
    };

    enum class LiquidFace : uint8_t
    {
        MinX,
        MaxX,
        MinY,
        MaxY,
        MinZ,
        MaxZ
    };

    enum class LiquidBoundaryType : uint8_t
    {
        Wall,
        Open // 外は圧力 0 の空気とし、外へ出た粒は消す。
    };

    /// 物の中で負、外で正の距離を返す。同じ位置なら、どのスレッドから呼んでも同じ値を返すこと。
    /// SetObstacles の中だけで呼ぶ。Context はその間、呼び出し側が保持する。
    using LiquidSignedDistanceFunction = double (*)(void* context, const LiquidVector3& position);

    struct LiquidObstacle
    {
        LiquidSignedDistanceFunction Distance = nullptr;
        void* Context = nullptr;
    };

    enum class LiquidSourceShape : uint8_t
    {
        Sphere,
        Box
    };

    enum class LiquidSourceMode : uint8_t
    {
        Continuous, // 歩の開始時刻が StartTime 以上 EndTime 未満なら、形の中を粒で満たす。
        Once        // StartTime ちょうどに 1 回だけ満たす。源を置いた時点で過ぎていれば次の歩で満たす。
    };

    struct LiquidSource
    {
        LiquidSourceShape Shape = LiquidSourceShape::Sphere;
        LiquidSourceMode Mode = LiquidSourceMode::Continuous;
        LiquidVector3 Center;
        double Radius = 0.1;                     // 球の半径（m）。仮の値。
        LiquidVector3 HalfExtents{0.1, 0.1, 0.1}; // 箱の各軸に沿った辺の長さの半分（m）。仮の値。
        LiquidVector3 Direction{0.0, -1.0, 0.0}; // 出す向き。既定は下向き。長さは 0 以外とし、箱では +Z 軸に使う。
        LiquidVector3 Up{0.0, 1.0, 0.0};        // 箱の +Y 軸の目安。Direction と平行なら別の軸を選ぶ。
        double Speed = 0.0;                      // 出す速さ（m/s）。0 以上で、既定は静止。
        double StartTime = 0.0;                  // 放出を始める時刻で歩を区切る。既定は計算開始時。
        double EndTime = 0.0;                    // Continuous のみ。StartTime 以上で、同値なら放出しない。ここでは歩を区切らない。
    };

    /// 密度は 1 に固定する。圧力には「時間刻み ÷ 密度」を掛けておく。
    struct LiquidSolverConfig
    {
        size_t CellCountX = 32; // 各軸の升目の数は仮に 32 とする。
        size_t CellCountY = 32;
        size_t CellCountZ = 32;
        double CellSize = 0.05;               // 升目の一辺（m）。仮の値。
        LiquidVector3 Origin;                 // 領域の最小の角。
        LiquidVector3 Gravity{0.0, -9.81, 0.0}; // 地表の標準重力を小数第 2 位に丸めた値（m/s²）。
        LiquidBoundaryType Boundaries[6] =    // LiquidFace の順。既定では全ての面を壁にする。
        {
            LiquidBoundaryType::Wall, LiquidBoundaryType::Wall,
            LiquidBoundaryType::Wall, LiquidBoundaryType::Wall,
            LiquidBoundaryType::Wall, LiquidBoundaryType::Wall
        };
        double CflNumber = 1.0;              // 1 歩で粒が進める升目の数の上限。範囲は (0, 5]。仮の値。
        double MaxTimeStep = 1.0 / 60.0;     // 刻みの上限（秒）。仮の値。
        double MinTimeStep = 1.0e-5;         // 高速でも計算を進めるための刻みの下限（秒）。仮の値。
        uint32_t ParticlesPerCellAxis = 2;   // 1 辺あたり 1～4 個。仮に 2 個とし、升目あたり 8 個を目標にする。
        double PressureTolerance = 1.0e-6;   // 残差の最大絶対値が右辺の最大絶対値のこの倍率を下回れば収束。仮の値。
        uint32_t PressureMaxIterations = 400; // 圧力の反復回数の上限。仮の値。
        double PreconditionerTau = 0.97;     // 修正不完全コレスキー分解の混合率。Bridson の教科書の値。
        double PreconditionerSigma = 0.25;   // 小さくなった対角を元に戻すしきい値。同書の値。
        uint32_t ExtrapolationLayers = 0;    // 速度を外へ延ばす層の数。0 なら ceil(CflNumber) + 2。
        // 液体の内側で、各軸の両隣の粒数が平均で目標数（1 辺の数の 3 乗）以上のときだけ下限まで補う。
        // 壁と固体は目標数として数え、空気や開いた境に面する升目には足さない。
        uint32_t MinParticlesPerCell = 0;    // 0 なら目標数の 3/8 を切り上げる。
        uint32_t MaxParticlesPerCell = 0;    // 超えた分の粒を減らす。0 なら目標数の 2 倍。
        size_t MaxParticleCount = 8u * 1024u * 1024u; // 粒の総数の上限。超える分は足さない。仮の値。
        uint64_t Seed = 0;                   // 粒の位置をずらす乱数の種。再現できるよう既定値を固定する。
        // スレッドの数では結果は変わらない。帯の大きさを変えると、合計を求めるときの加算順が変わり、
        // 結果のビットが変わる。結果を比べるときは同じ値にする。
        size_t BandSize = 0;                 // 並列に処理する帯あたりの要素数。0 なら既定の大きさを使う。
        Thread::JobSystem* Jobs = nullptr;   // 呼び出し側が所有する。指定がなければ直列で計算する。
    };

    enum class LiquidResult : uint8_t
    {
        Success,
        NotInitialized,
        InvalidConfig,
        InvalidDimensions,
        CellCountOverflow,
        InvalidSource,
        InvalidObstacle,
        InvalidTimeStep,
        AllocationFailed,
        NumericalFailure
    };

    [[nodiscard]] const char* GetLiquidResultName(LiquidResult result) noexcept;

    /// Advance では時間と粒の増減を合計し、圧力の反復回数と相対残差は全ての歩の最大値を返す。
    struct LiquidStepResult
    {
        LiquidResult Result = LiquidResult::Success;
        double TimeStep = 0.0;            // 実際に進めた時間（秒）。
        uint32_t StepCount = 0;           // 進めた歩数。Step の成功時は 1。
        uint32_t PressureIterations = 0;  // 圧力の反復回数。
        double PressureResidual = 0.0;    // 反復終了時の相対残差。
        bool bPressureConverged = true;   // 全ての歩で収束したか。
        size_t ParticleCount = 0;         // 計算終了時の粒の数。
        size_t EmittedCount = 0;          // 源から出た粒の数。
        size_t OutflowCount = 0;          // 開いた境から出て消えた粒の数。
        size_t ReseedAddedCount = 0;      // 偏りを直すために足した粒の数。
        size_t ReseedRemovedCount = 0;    // 偏りを直すために消した粒の数。
        size_t DroppedCount = 0;          // 総数の上限で足せなかった粒の数。
    };

    /// 入力の検査で失敗したときは、状態を一切変えない。
    /// 計算中に有限でない値が出たら NumericalFailure を返す。以後、Initialize が成功するまで
    /// Step は NumericalFailure を返し続ける。圧力が反復の上限までに収束しなくても計算は続け、
    /// bPressureConverged を false にして知らせる。
    class LiquidSolver final
    {
    public:
        LiquidSolver() noexcept;
        ~LiquidSolver();
        LiquidSolver(const LiquidSolver&) = delete;
        LiquidSolver& operator=(const LiquidSolver&) = delete;

        /// 粒、遮る物、源がない状態で計算を始める。
        [[nodiscard]] LiquidResult Initialize(const LiquidSolverConfig& config);

        /// 遮る物を全て置き換える。複数の物が重なるときは符号付き距離の最小値を使う。
        /// 粒は、升目の角で測った距離を補間して求めた面を越えない。
        /// 厚みが升目の幅の約 2 倍に満たない板や殻は、向きや位置によって穴が開いたり消えたりする。
        /// 薄い物を扱うときは、升目を細かくするか、物に厚みを持たせること。
        /// 中心が遮る物の中にある升目では圧力を解かないため、その升目の粒には圧力が働かない。
        /// こうした升目にも粒数の上限（MaxParticlesPerCell）を適用する。
        [[nodiscard]] LiquidResult SetObstacles(Container::Span<const LiquidObstacle> obstacles);

        /// 源を全て置き換える。
        [[nodiscard]] LiquidResult SetSources(Container::Span<const LiquidSource> sources);

        /// 粒の速さから maxTimeStep 以下の刻みを決め、1 歩進める。
        /// 次の放出の StartTime で歩を区切る。EndTime では区切らない。
        [[nodiscard]] LiquidStepResult Step(double maxTimeStep);

        /// ちょうど duration 秒進むまで歩を繰り返す。
        /// Step と同じく放出の StartTime で歩を区切り、EndTime では区切らない。
        [[nodiscard]] LiquidStepResult Advance(double duration);

        [[nodiscard]] bool IsInitialized() const noexcept;

        /// 0 で自動設定を指定した欄には、実際に使う値が入る。
        [[nodiscard]] const LiquidSolverConfig& GetConfig() const noexcept;
        [[nodiscard]] double GetElapsedTime() const noexcept;
        [[nodiscard]] uint64_t GetStepIndex() const noexcept;
        [[nodiscard]] size_t GetParticleCount() const noexcept;

        /// 位置と速度の配列は同じ順で粒を参照する。状態を更新したら取得し直すこと。
        [[nodiscard]] Container::Span<const LiquidVector3> GetParticlePositions() const noexcept;
        [[nodiscard]] Container::Span<const LiquidVector3> GetParticleVelocities() const noexcept;

        /// スレッド数による差を調べるため、粒の位置、速度、傾きと時刻のビット列から FNV-1a64 を求める。
        [[nodiscard]] uint64_t ComputeStateHash() const noexcept;

    private:
        LiquidDetail::LiquidSolverState* m_State = nullptr;
    };
}
