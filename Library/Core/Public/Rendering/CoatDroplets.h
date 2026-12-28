// 濡れた毛の表面の動きと身震いから、水滴の放出位置と初速、個数を決める。
#pragma once

#include "Asset/SurfaceSampleTable.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Math/Matrix4x4.h"
#include "Math/Vector3.h"
#include "Resource/SkeletalGltfData.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct SkinnedMeshVertex;

    /// 速さは m/s、大きさは m。身震いの放出率は濡れ度と重みがともに 1 のときの 1 点あたりの個数/秒。
    struct CoatDropletTuning
    {
        uint32_t PointCount = 256;
        uint32_t MaxPerFrame = 64;
        uint32_t MaxLive = 1024;
        float Gain = 0.03f;
        float SpeedThreshold = 1.5f;
        float SpeedExponent = 2.0f;
        float ShakeRate = 4.0f;
        float NormalSpeedMin = 1.0f;
        float NormalSpeedMax = 3.0f;
        float ConeAngleDegrees = 25.0f;
        float SizeMin = 0.004f;
        float SizeMax = 0.012f;
    };

    struct CoatDropletSurfacePoint
    {
        Skeletal::SkeletalVertex Vertices[3];
        float Barycentrics[3] = {};
        float FaceSign = 1.0f;  ///< 頂点法線と外積の向きが一致すれば 1、逆なら −1、判定できなければ 0。
        double Weight = 0.0;
    };

    /// 濡れやすさが正の有限値の点だけを選ぶ。1 を超える値は 1 とする。
    /// 全点を使えるときの重みは各点の濡れやすさ。間引くときは累積和を等分し、
    /// 濡れやすさが 0 の点も含めた有効な標本の平均を重みとする。同じ点を複数回選ぶことがある。
    void SelectCoatDropletPoints(Container::Span<const Skeletal::SurfaceSampleRecord> samples,
                                 Container::Span<const SkinnedMeshVertex> vertices,
                                 Container::Span<const float> susceptibility, uint32_t pointCount,
                                 Container::VariableArray<CoatDropletSurfacePoint>& outPoints);

    /// ワールド空間の位置（m）、単位法線、速度（m/s）。
    struct CoatDropletPointState
    {
        Math::Vector3 Position;
        Math::Vector3 Normal;
        Math::Vector3 Velocity;
        bool bNormalValid = false;
    };

    /// 点を選び直したら bHasPreviousPositions を false にする。前回位置がないか、経過秒数が正の有限値でなければ速度は 0。
    /// 位置が非有限なら配列を空にして false を返す。
    [[nodiscard]] bool EvaluateCoatDropletPoints(Container::Span<const CoatDropletSurfacePoint> points,
                                                 Container::Span<const Math::Matrix4x4> palette,
                                                 const Math::Matrix4x4& ownerWorld, double deltaSeconds,
                                                 bool bHasPreviousPositions,
                                                 Container::VariableArray<CoatDropletPointState>& inOutStates);

    /// 水滴の放出要求。位置（m）、初速（m/s）、法線はワールド空間。大きさは m。
    struct DropletEmitRequest
    {
        Math::Vector3 Position;
        Math::Vector3 Velocity;
        Math::Vector3 Normal;
        uint32_t Count = 0;
        float Size = 0.0f;
    };

    struct CoatDropletPlanInput
    {
        Container::Span<const CoatDropletPointState> States;
        Container::Span<const CoatDropletSurfacePoint> Points;
        double Wetness = 0.0;
        double DeltaSeconds = 0.0;
        double ShakeSeconds = 0.0;  ///< このフレームで身震いしていた秒数。0 から DeltaSeconds に収める。
        uint32_t LiveCount = 0;
        uint64_t ComponentId = 0;
        uint64_t Frame = 0;
    };

    class CoatDropletPlanner
    {
    public:
        /// 出力を置き換え、フレームの上限と生存数の空きの両方に収まる放出個数を返す。
        /// 1 粒ごとに初速と大きさを抽選し、初速が有限の粒だけを Count = 1 の要求として追加する。
        /// States と Points は同じ順で渡す。要素数が異なる場合は 0 個。
        /// 濡れ度や経過秒数が正の有限値でない場合と係数が不正な場合は 0 個。
        /// 法線が無効な点と、身震いがなく速さがしきい値以下の点からは放出しない。
        static uint32_t Plan(const CoatDropletTuning& tuning, const CoatDropletPlanInput& input,
                             Container::VariableArray<DropletEmitRequest>& outRequests);
    };

    /// 消える時刻（秒）ごとに個数を記録する。時刻が戻っても、すでに消えた水滴は数え直さない。
    class CoatDropletLiveLedger
    {
    public:
        void Expire(double nowSeconds);
        void Add(double expirySeconds, uint32_t count);
        [[nodiscard]] uint32_t GetLiveCount() const;
        void Clear();

    private:
        struct Entry
        {
            double ExpirySeconds;
            uint32_t Count;
        };
        Container::VariableArray<Entry> m_Entries;
        uint64_t m_LiveCount = 0;
    };
} // 名前空間 NorvesLib::Core::Rendering
