// 洞窟の形を表す符号付き距離と、壁や床に加える変位を勾配とともに求める。
#pragma once

#include "Container/Span.h"

#include <cmath>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct CaveVector3
    {
        double X = 0, Y = 0, Z = 0;
    };

    // 同じ値の面や区間は、どれも同じ向きに点を動かしたときの変化量で比べる。
    inline constexpr CaveVector3 SweepDirection{0.4472135954999579, 0.5477225575051661, 0.7071067811865476};

    inline CaveVector3 operator+(const CaveVector3& a, const CaveVector3& b)
    {
        return {a.X + b.X, a.Y + b.Y, a.Z + b.Z};
    }

    inline CaveVector3 operator-(const CaveVector3& a, const CaveVector3& b)
    {
        return {a.X - b.X, a.Y - b.Y, a.Z - b.Z};
    }

    inline CaveVector3 operator-(const CaveVector3& v)
    {
        return {-v.X, -v.Y, -v.Z};
    }

    inline CaveVector3 operator*(const CaveVector3& v, double scale)
    {
        return {v.X * scale, v.Y * scale, v.Z * scale};
    }

    inline CaveVector3 operator*(double scale, const CaveVector3& v)
    {
        return v * scale;
    }

#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#endif
    inline double CaveDot(const CaveVector3& a, const CaveVector3& b)
    {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }

    inline double CaveLength(const CaveVector3& v)
    {
        return std::sqrt(CaveDot(v, v));
    }

    // 形の内側は負。勾配は値が増える向きで、合成後は単位長とは限らない。
    struct CaveFieldSample
    {
        double Distance = 0;
        CaveVector3 Gradient;
    };

    void CaveSinCosDegrees(double degrees, double& outSin, double& outCos);

    CaveFieldSample SampleCaveEllipsoid(const CaveVector3& local, const CaveVector3& semiAxes);
    CaveFieldSample SampleCaveRoundedBox(const CaveVector3& local, const CaveVector3& halfExtents, double cornerRadius);

    struct CaveSweepPoint
    {
        CaveVector3 Center;
        double RadiusHorizontal = 0, RadiusVertical = 0;
    };

    // 床を切らない場合は floorFlatness を負にする。区間がないか距離が limit 以上なら out を変更しない。
    bool SampleCaveSweep(Core::Container::Span<const CaveSweepPoint> points, double floorFlatness,
                         const CaveVector3& p, const CaveFieldSample& wallOffset, const CaveFieldSample& floorOffset,
                         double limit, CaveFieldSample& out);

    CaveFieldSample CaveSmoothUnion(const CaveFieldSample& a, const CaveFieldSample& b, double blend);
    CaveFieldSample CaveSmoothIntersection(const CaveFieldSample& a, const CaveFieldSample& b, double blend);

    // 勾配の上限は、各定数を波長または層の遷移幅で割った値。
    inline constexpr double CaveNoiseSlopeLimit = 8.0;
    inline constexpr double CaveStrataSlopeLimit = 3.0;

    CaveFieldSample SampleCaveNoise(const CaveVector3& p, double wavelength, uint32_t seed);
    CaveFieldSample SampleCaveStrata(double y, double thickness, double edgeRatio, uint32_t seed);
} // namespace NorvesLib::Tools::AssetCook
