// 飛行する動物の操舵に使う状態、地形と障害物への問い合わせ、固定歩の計算を定義する。
#pragma once

#include "AI/Ports/INavTerrainSource.h"
#include "AI/Steering/SteeringBehaviors.h"
#include "Math/Quaternion.h"
#include "Math/Vector3.h"
#include <cstdint>

namespace NorvesLib::Modules::AI::Flight
{
    enum class EFlightMode : uint8_t { Perched, TakingOff, Cruising, Landing };

    struct FlightParams
    {
        float MinAltitude = 3.0f;     // 巡航中の地面からの最低高度（m）
        float MaxAltitude = 30.0f;    // 地面からの最高高度（m）
        float CruiseAltitude = 8.0f;  // 空中待機・離陸後に保つ高度（m）
        float MaxSpeed = 10.0f;       // 速さの上限（m/s）
        float MinAirSpeed = 0.0f;     // 巡航時の水平の最低速（m/s）。0 ならホバーできる。
        float MaxAcceleration = 12.0f; // 加速度の上限（m/s²）
        float TurnRateBySpeed[4] = {6.0f, 4.0f, 3.0f, 2.0f}; // 速度比 0、1/3、2/3、1 の旋回率（rad/s）
        float MaxClimbRate = 4.0f;    // 上昇速度の上限（m/s）
        float MaxDescentRate = 5.0f;  // 下降速度の上限（m/s）
        float MaxBankAngle = 0.6f;    // バンク角の上限（rad）
        float BankRate = 2.5f;        // バンク角の変化率の上限（rad/s）
        float BodyRadius = 0.25f;     // 掃引球の半径と中心の最低地上高（m）。操舵系が所有者の球コライダーの半径と拡大率に合わせて置き換える。
        float AvoidLookAheadTime = 1.0f; // 障害物の先読み時間（s）
        float AvoidSkin = 0.02f;         // 障害物の手前に残す隙間（m）
        float AltitudeLookAhead = 1.0f;  // 地形の先読み時間（s）
        float TakeoffClimbSpeed = 3.0f;      // 離陸時の上昇速度（m/s）
        float LandingApproachHeight = 2.0f;  // 止まり木の上の進入点の高さ（m）
        float LandingStartRadius = 1.5f;     // 着陸へ移る進入点からの水平距離（m）
        float LandingDescentSpeed = 1.5f;    // 着陸時の下降速度の上限（m/s）
        float PerchArriveRadius = 0.2f;      // 止まったとみなす距離（m）
        float WanderAltitudeRate = 0.35f;    // 徘徊高度の最大変化率（帯の幅に対する割合/s）
    };

    /// 非有限・負の値を既定値へ戻し、高度帯とバンク角の範囲を整える。
    FlightParams SanitizeFlightParams(const FlightParams& params);
    /// 飛行の速さ・加速度・旋回率を操舵の上限に写す。
    Steering::SteeringLimits ToSteeringLimits(const FlightParams& params);

    struct FlightState
    {
        EFlightMode Mode = EFlightMode::Cruising;
        Math::Vector3 Position;
        Math::Vector3 Velocity;
        float Heading = 0.0f;        // +Z を 0、+X 側を正とするヨー（rad）
        float Bank = 0.0f;           // 右旋回で内側へ傾いたとき正（rad）
        float WanderAltitude = 0.0f; // 地面から測る徘徊の目標高度（m）
        uint32_t WanderRng = 0;      // 高度の徘徊に使う個体ごとの乱数状態
        bool bInitialized = false;
        Math::Vector3 LandingPerchPosition; // 着陸中に追っている、地形に合わせた止まり木の位置
    };

    struct FlightProbeHit
    {
        float Distance = 0.0f;  // 掃引の始点から当たりまでの距離（m）
        Math::Vector3 Normal;   // 当たった面から球へ向く単位法線
        bool bStartPenetrating = false;
    };

    enum class EFlightProbeResult : uint8_t { NoHit, Hit, Failed };

    class IFlightObstacleProbe
    {
    public:
        virtual ~IFlightObstacleProbe() = default;
        /// 始点から単位方向へ球を掃引する。始点で触れて離れていく当たりを飛ばし、
        /// Hit のときだけ、最初に動きを塞ぐ当たりを outHit に返す。
        virtual EFlightProbeResult SweepSphere(const Math::Vector3& origin, float radius, const Math::Vector3& direction,
                                               float maxDistance, FlightProbeHit& outHit) const = 0;
    };

    enum class EFlightCommand : uint8_t { Fly, Hold, TakeOff, Perch };

    struct FlightCommand
    {
        EFlightCommand Kind = EFlightCommand::Fly;
        Math::Vector3 PerchPosition;  // 止まり木に着いたときの球の中心
        bool bVerticalWander = false; // 飛行中に目標高度を帯の中で揺らす
        Math::Vector3 FlockVelocity;  // 群れの分離・整列・結合の重みつき和（m/s）
    };

    struct FlightAltitudeBand
    {
        float Ground = 0.0f; // 地面のワールド高さ（m）
        float Min = 0.0f;    // 巡航時に許す中心の最低位置（m）
        float Max = 0.0f;    // 中心の最高位置（m）
    };

    /// 指定地点の地面から巡航の帯を求める。非有限の地面は 0 m とする。
    FlightAltitudeBand EvaluateAltitudeBand(float x, float z, const INavTerrainSource& terrain, const FlightParams& params);

    /// 地上高が最低巡航高度の半分未満なら静止、それ以外は巡航として初期化する。
    void InitializeFlightState(FlightState& state, const Math::Vector3& position, const Math::Vector3& velocity,
                               float heading, uint32_t wanderSeed, const INavTerrainSource& terrain,
                               const FlightParams& params);

    /// 目標をその地点の高度帯に収め、飛行面で追跡する希望速度を返す。
    Math::Vector3 FlightSeek(const Steering::SteeringKinematics& self, const Math::Vector3& target,
                             const FlightParams& params, const INavTerrainSource& terrain);
    /// 目標をその地点の高度帯に収め、停止半径までに減速する希望速度を返す。
    Math::Vector3 FlightArrive(const Steering::SteeringKinematics& self, const Math::Vector3& target, float stopRadius,
                               const FlightParams& params, const INavTerrainSource& terrain);

    struct FlightStepResult
    {
        Math::Vector3 Position;    // この歩の後の球の中心
        Math::Vector3 Velocity;    // 実際の変位を歩の長さで割った速度
        Math::Quaternion Rotation; // ヨーとバンクによる姿勢
        float Bank = 0.0f;
        EFlightMode Mode = EFlightMode::Cruising;
        bool bObstacleHit = false;
        bool bProbeFailed = false;
    };

    /// 1 固定歩を積分する。未初期化または無効な刻みなら状態を保存し、速度 0 の結果を返す。
    /// 止まり木からは離陸・移動の要求で上昇し、最低巡航高度で巡航へ移る。止まり木への接近後は
    /// 真上から降り、到着半径内で止まり木まで掃引が通れば止まり木で、手前わずかで触れれば接触位置で静止する。
    /// 着陸を中断したときは高度に応じて上昇または巡航を再開する。モードの遷移は各歩で最大 1 回とする。
    /// 掃引の照会が失敗した歩は状態を歩の前へ戻し、始点に留まる。
    /// 障害物の問い合わせを省くときは probe に nullptr を渡す。
    FlightStepResult StepFlight(FlightState& state, const FlightParams& params, const Math::Vector3& desiredVelocity,
                                const FlightCommand& command, const INavTerrainSource& terrain,
                                const IFlightObstacleProbe* probe, float dt);
}
