#pragma once

#include "Rendering/GridSimulationTypes.h"

namespace NorvesLib::Core::Rendering
{
    inline constexpr Identity GasVelocityGridName = "Velocity"_id;
    inline constexpr Identity GasDensityTemperatureGridName = "DensityTemperature"_id;
    inline constexpr Identity GasPreviousVelocityGridName = "PreviousVelocity"_id;
    inline constexpr Identity GasPreviousDensityTemperatureGridName = "PreviousDensityTemperature"_id;
    inline constexpr Identity GasPressureStageName = "GasPressure"_id;

    inline constexpr float GasInputSource = 1.0f;
    inline constexpr float GasInputCircle = 2.0f;
    inline constexpr float GasInputBox = 3.0f;
    inline constexpr uint32_t GasSimulationMinResolution = 16u;
    inline constexpr uint32_t GasSimulationMaxResolution = 1024u;
    inline constexpr uint32_t GasSimulationMaxSources = 64u;
    inline constexpr uint32_t GasSimulationMaxObstacles = 64u;

    /** @brief 板の中心を原点とし、位置と速度は U、V の順に指定する。既定値は仮の値。 */
    struct GasSource
    {
        float PositionMeters[2] = {};
        float RadiusMeters = 0.25f;
        float VelocityMetersPerSecond[2] = {};
        float Density = 1.0f;
        float TemperatureDeltaKelvin = 0.0f; // 周囲との温度差
        // 各値を指定値に近づける速さ（1/s）。0 の成分は変更しない。
        float VelocityRatePerSecond = 20.0f;
        float DensityRatePerSecond = 20.0f;
        float TemperatureRatePerSecond = 20.0f;
        float EdgeSoftness = 0.5f; // 半径に対するぼかし幅の割合
    };

    enum class GasObstacleShape : uint8_t
    {
        Circle,
        Box
    };

    /** @brief 位置と速度は源と同じ座標で指定する。回転は U から V に向かう向きが正。既定値は仮の値。 */
    struct GasObstacle
    {
        GasObstacleShape Shape = GasObstacleShape::Circle;
        float PositionMeters[2] = {};
        float RadiusMeters = 0.25f;
        float HalfSizeMeters[2] = {0.25f, 0.25f};
        float RotationRadians = 0.0f;
        float VelocityMetersPerSecond[2] = {};
        float AngularVelocityRadiansPerSecond = 0.0f;
    };

    /** @brief 温度差による浮力の係数を除き、既定値は仮の値。 */
    struct GasSimulationSettings
    {
        /** @brief false なら計算を止める。登録済みで距離の上限内なら、稼働領域に割り当てた後の登録枠とメモリに余裕がある限り画像を残す。 */
        bool bEnabled = true;
        float FixedStepSeconds = 1.0f / 60.0f;
        uint32_t MaxStepsPerFrame = 2u;
        float TimeScale = 1.0f;
        uint32_t PressureIterations = 40u;
        float PressureWarmStart = 0.9f;
        float MacCormackStrength = 1.0f;
        float DensityWeight = 0.1f; // 密度 1 あたりの下向き加速度（m/s²）
        // 室温の空気の浮力による加速度 a ≈ g × ΔT / T。周囲の温度 T を 293.15 K とする。
        float TemperatureLift = 9.80665f / 293.15f;
        float VorticityStrength = 2.0f;
        float DensityDecayPerSecond = 0.2f;
        float TemperatureDecayPerSecond = 0.5f;
        float VelocityDecayPerSecond = 0.05f;
        float MaxSpeedMetersPerSecond = 30.0f; // 速度の各成分の絶対値の上限
        bool bClosedMinU = false;
        bool bClosedMaxU = false;
        bool bClosedMinV = false;
        bool bClosedMaxV = false;
    };

    /** @brief 世界に置く長方形の板。U が格子の X、V が格子の Z に対応する。解像度と升目の一辺は仮の値。 */
    struct GasDomainDesc
    {
        Identity Name;
        uint32_t Width = 128u;
        uint32_t Height = 128u;
        float CellSizeMeters = 0.05f;
        double CenterMeters[3] = {};
        float AxisU[3] = {1.0f, 0.0f, 0.0f};
        float AxisV[3] = {0.0f, 1.0f, 0.0f};
        uint32_t ResetSerial = 0u; // 値を変えると、この領域の計算を初期化する。
        GasSimulationSettings Settings;
        Container::VariableArray<GasSource> Sources;
        Container::VariableArray<GasObstacle> Obstacles;
    };

    /**
     * @brief 計算する領域の数と距離の上限。停止中の領域は稼働数に含めない。
     * 場面または品質の稼働数の上限が 0 なら、停止中の画像も残さない。既定値はすべて仮の値。
     */
    struct GasSimulationLimits
    {
        uint32_t MaxActiveDomains = 4u;
        double MaxDistanceMeters = 80.0;
        // 登録済みの領域は距離をこの割合だけ短く見て選ぶ。0 なら実際の距離が近い順に選ぶ。
        // 未登録の領域は、距離の上限から同じ割合を引いた距離以内で動かし始める。
        double HysteresisRatio = 0.1;
    };

    struct GasSimulationScene
    {
        GasSimulationLimits Limits;
        Container::VariableArray<GasDomainDesc> Domains;

        void Clear()
        {
            Limits = {};
            Domains.clear();
        }
    };

    struct GasSimulationSanitizeResult
    {
        size_t DroppedDomains = 0;
        size_t DroppedSources = 0;
        size_t DroppedObstacles = 0;
    };

    /** @brief 有効な領域を初出順に並べ、同名なら最後の指定を使う。除外数には置き換えた領域とその入力も含む。 */
    GasSimulationSanitizeResult SanitizeGasSimulationScene(const GasSimulationScene& in, GasSimulationScene& out);

    Identity GetGasGridDomainName(Identity name);
    /** @brief 整えた領域から、固定した格子と計算の段を組み立てる。 */
    GridSimulationDomainDesc BuildGasGridDomain(const GasDomainDesc& desc, uint32_t pressureIterations);
    /** @brief 整えた領域から、遮る物、源の順に入力を並べる。 */
    GridSimulationFrameInput BuildGasFrameInput(const GasDomainDesc& desc, bool bReset);
    /** @brief 軸を直交させて長さを 1 に整えた板と、世界座標の点との最短距離（m）を返す。 */
    double CalculateGasDomainDistance(const GasDomainDesc& desc, const double worldPosition[3]);

    /** @brief 主カメラからの距離と、格子への登録状況、計算の有効・無効を表す。 */
    struct GasDomainCandidate
    {
        double DistanceMeters = 0.0;
        bool bActive = false; // 停止中も含め、格子に登録済みなら true。
        bool bEnabled = true;
    };

    /**
     * @brief 距離の条件を満たす候補から、計算する領域と停止中に画像を残す領域の添字を別々に返す。
     * 登録済みの距離を割り引いて近い順に計算し、残った登録枠には停止中の登録済み領域を近い順に残す。
     * maxActive は場面と品質の上限の小さい方で、0 なら両方とも空。availableSlots は気体が使える登録枠の総数。
     */
    void SelectGasDomains(Container::Span<const GasDomainCandidate> candidates, const GasSimulationLimits& limits,
        uint32_t maxActive, uint32_t availableSlots, Container::VariableArray<uint32_t>& outSelected,
        Container::VariableArray<uint32_t>& outRetained);
} // 名前空間 NorvesLib::Core::Rendering
