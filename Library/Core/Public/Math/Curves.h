#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <type_traits>

namespace NorvesLib::Math
{
    // G1の最小曲線。時間は非負・厳密昇順、値は有限float。所有権を持たない。
    struct CurveKeyframe
    {
        double Time = 0;
        float Value = 0;
    };

    template<typename Key>
    inline bool IsValidPiecewiseLinearCurve(Core::Container::Span<const Key> keys)
    {
        static_assert(std::is_same_v<decltype(Key::Time), double> && std::is_same_v<decltype(Key::Value), float>);
        if (!keys.empty() && keys.data() == nullptr)
        {
            return false;
        }
        double previous = -1;
        for (size_t index = 0; index < keys.size(); ++index)
        {
            const auto& key = keys[index];
            if (!std::isfinite(key.Time) || key.Time < 0 || key.Time <= previous || !std::isfinite(key.Value))
            {
                return false;
            }
            previous = key.Time;
        }
        return true;
    }

    // 検証済みkey列と有限time専用。入力定義を保有する呼出側で検証を済ませる。
    // 空は0、区間外は端点保持。値の用途別clampは呼出側が行う。
    template<typename Key>
    inline double EvaluatePiecewiseLinearUnchecked(Core::Container::Span<const Key> keys, double time)
    {
        static_assert(std::is_same_v<decltype(Key::Time), double> && std::is_same_v<decltype(Key::Value), float>);
        if (keys.empty())
        {
            return 0;
        }
        if (time <= keys.front().Time)
        {
            return keys.front().Value;
        }
        for (size_t index = 1; index < keys.size(); ++index)
        {
            const auto& right = keys[index];
            if (time <= right.Time)
            {
                const auto& left = keys[index-1];
                const double alpha = (time-left.Time)/(right.Time-left.Time);
                return std::lerp(static_cast<double>(left.Value), static_cast<double>(right.Value), alpha);
            }
        }
        return keys.back().Value;
    }

    // 失敗時はoutValueを保持。timeは有限なら負も許可し先頭値を返す。
    template<typename Key>
    inline bool TryEvaluatePiecewiseLinear(Core::Container::Span<const Key> keys, double time, double& outValue)
    {
        if (!std::isfinite(time) || !IsValidPiecewiseLinearCurve(keys))
        {
            return false;
        }
        outValue = EvaluatePiecewiseLinearUnchecked(keys, time);
        return true;
    }

    enum class ECurveEasing : uint8_t
    {
        Linear, Power, Expo, SmoothStep
    };

    // 正規化値[0,1]を評価する。Powerのparameterは正、Expoは[0,1]。
    // Linear/SmoothStepはparameterを使わないが有限であることを要求する。失敗時は出力を保持。
    inline bool TryEvaluateEasing(ECurveEasing kind, double value, double parameter, double& outValue)
    {
        if (!std::isfinite(value) || value < 0 || value > 1 || !std::isfinite(parameter))
        {
            return false;
        }
        double result;
        switch (kind)
        {
        case ECurveEasing::Linear:
            result = value;
            break;
        case ECurveEasing::Power:
            if (parameter <= 0)
            {
                return false;
            }
            result = std::pow(value, parameter);
            break;
        case ECurveEasing::Expo:
            if (parameter < 0 || parameter > 1)
            {
                return false;
            }
            result = value*(1.0-parameter) + value*value*value*parameter;
            break;
        case ECurveEasing::SmoothStep:
            result = value*value*(3.0-2.0*value);
            break;
        default:
            return false;
        }
        outValue = result;
        return true;
    }

    struct CatmullRomSample
    {
        Vector3 Position;
        float SegmentT = 0.0f; // 区間番号に区間内の t を足した値。制御点では整数になる。
    };

    namespace CatmullRomDetail
    {
        struct Point
        {
            double x, y, z;
        };

        // 制御点や出力点を、節点と弦の計算に使う倍精度へ移す。
        inline Point Widen(const Vector3& p)
        {
            return {p.x, p.y, p.z};
        }

        // 曲線上の点を出力用の精度へ丸める。
        inline Vector3 ToVector3(const Point& p)
        {
            return {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
        }

        // a から b へ t で補間する。区間外では同じ直線に沿って外挿する。
        inline Point Blend(const Point& a, const Point& b, double t)
        {
            return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t)};
        }

        // 2 点間の距離の二乗を返す。
        inline double DistanceSquared(const Point& a, const Point& b)
        {
            const double x = b.x - a.x, y = b.y - a.y, z = b.z - a.z;
            return x*x + y*y + z*z;
        }

        // 求心パラメータの節点間隔を返す。重なった点にも正の間隔を与える。
        inline double KnotStep(const Point& a, const Point& b)
        {
            return (std::max)(1e-4, std::sqrt(std::sqrt(DistanceSquared(a, b))));
        }

        struct Segment
        {
            Point P0, P1, P2, P3;
            double Left = KnotStep(P0, P1);
            double Span = KnotStep(P1, P2);
            double Right = KnotStep(P2, P3);

            // Barry–Goldman の各段を節点からの相対距離で評価し、区間の両端はそのまま返す。
            Point Evaluate(double t) const
            {
                if (t <= 0.0 || DistanceSquared(P1, P2) == 0.0)
                {
                    return P1;
                }
                if (t >= 1.0)
                {
                    return P2;
                }
                const double fromStart = t * Span;
                const double toEnd = (1.0 - t) * Span;
                const Point a0 = Blend(P1, P0, -fromStart / Left);
                const Point a1 = Blend(P1, P2, t);
                const Point a2 = Blend(P2, P3, -toEnd / Right);
                const Point b0 = Blend(a1, a0, toEnd / (Left + Span));
                const Point b1 = Blend(a1, a2, fromStart / (Span + Right));
                return Blend(b0, b1, t);
            }
        };

        // 曲線上の点から有限の弦への最短距離の二乗を返す。長さゼロの弦は点として扱う。
        inline double ChordErrorSquared(const Point& p, const Point& a, const Point& b, double lengthSquared)
        {
            const Point offset{p.x - a.x, p.y - a.y, p.z - a.z};
            const Point chord{b.x - a.x, b.y - a.y, b.z - a.z};
            const double dot = offset.x*chord.x + offset.y*chord.y + offset.z*chord.z;
            const double t = lengthSquared > 0.0 ? std::clamp(dot / lengthSquared, 0.0, 1.0) : 0.0;
            return DistanceSquared(offset, {t*chord.x, t*chord.y, t*chord.z});
        }

        struct Subdivision
        {
            const Segment& Curve;
            double Index;
            double MaxSpacingSquared;
            double MaxErrorSquared;
            Core::Container::VariableArray<CatmullRomSample>& Samples;

            // 左端は出力済み。間隔と弦の誤差を満たす右端を順に足し、分割できなければ false を返す。
            bool Append(double start, double end, const Vector3& right, unsigned depth) const
            {
                const Point a = Widen(Samples.back().Position);
                const Point b = Widen(right);
                const double lengthSquared = DistanceSquared(a, b);
                if (!std::isfinite(lengthSquared))
                {
                    return false;
                }
                const double middle = std::midpoint(start, end);
                const Point midPoint = Curve.Evaluate(middle);
                if (lengthSquared <= MaxSpacingSquared &&
                    ChordErrorSquared(midPoint, a, b, lengthSquared) <= MaxErrorSquared &&
                    ChordErrorSquared(Curve.Evaluate(std::midpoint(start, middle)), a, b, lengthSquared) <= MaxErrorSquared &&
                    ChordErrorSquared(Curve.Evaluate(std::midpoint(middle, end)), a, b, lengthSquared) <= MaxErrorSquared)
                {
                    if (right != Samples.back().Position)
                    {
                        const float segmentT = static_cast<float>(Index + end);
                        if (segmentT <= Samples.back().SegmentT)
                        {
                            return false;
                        }
                        Samples.push_back({right, segmentT});
                    }
                    else if (end == 1.0)
                    {
                        Samples.back().SegmentT = static_cast<float>(Index + end);
                    }
                    return true;
                }
                if (depth == 20)
                {
                    return false;
                }
                return Append(start, middle, ToVector3(midPoint), depth + 1) &&
                       Append(middle, end, right, depth + 1);
            }
        };
    }

    // 求心 Catmull–Rom 曲線の p1 から p2 を評価する。t は [0,1] に制限し、両端では制御点を返す。
    inline Vector3 EvaluateCentripetalCatmullRom(const Vector3& p0, const Vector3& p1,
        const Vector3& p2, const Vector3& p3, float t)
    {
        using namespace CatmullRomDetail;
        const Segment curve{Widen(p0), Widen(p1), Widen(p2), Widen(p3)};
        return ToVector3(curve.Evaluate(t));
    }

    // 出力を空にしてから、点の間隔と弦の誤差を満たす順に点を並べる。連続して重なる制御点は最初の番号でまとめる。
    // 入力が空・非有限、許容値が非正、または精度や分割の上限で条件を満たせない場合は空のまま false を返す。
    inline bool DensifyCentripetalCatmullRom(Core::Container::Span<const Vector3> controlPoints,
        float maxSpacing, float maxChordError, Core::Container::VariableArray<CatmullRomSample>& outSamples)
    {
        using namespace CatmullRomDetail;
        outSamples.clear();
        if (controlPoints.empty() || !controlPoints.data() ||
            !std::isfinite(maxSpacing) || maxSpacing <= 0 || !std::isfinite(maxChordError) || maxChordError <= 0)
        {
            return false;
        }
        for (const Vector3& point : controlPoints)
        {
            if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
            {
                return false;
            }
        }

        outSamples.push_back({controlPoints.front(), 0.0f});
        for (size_t i = 0; i + 1 < controlPoints.size(); ++i)
        {
            if (controlPoints[i] == controlPoints[i + 1])
            {
                continue;
            }
            const Point a = Widen(controlPoints[i]), b = Widen(controlPoints[i + 1]);
            const Point before = i > 0 ? Widen(controlPoints[i - 1]) : Blend(a, b, -1.0);
            const Point after = i + 2 < controlPoints.size() ? Widen(controlPoints[i + 2]) : Blend(b, a, -1.0);
            const Segment curve{before, a, b, after};
            const double index = static_cast<double>(i);
            const Subdivision subdivision{curve, index, static_cast<double>(maxSpacing) * maxSpacing,
                static_cast<double>(maxChordError) * maxChordError, outSamples};
            const double count = std::ceil(std::sqrt(DistanceSquared(a, b)) / maxSpacing);
            // 末尾の二つの分点を SegmentT で区別できない場合は、整数への変換前に止める。
            if (static_cast<float>(index + 1.0 - 1.0 / count) == static_cast<float>(index + 1.0))
            {
                outSamples.clear();
                return false;
            }
            double start = 0.0;
            for (size_t part = 1; part <= static_cast<size_t>(count); ++part)
            {
                const double end = static_cast<double>(part) / count;
                if (!subdivision.Append(start, end, ToVector3(curve.Evaluate(end)), 0))
                {
                    outSamples.clear();
                    return false;
                }
                start = end;
            }
        }
        return true;
    }
}
