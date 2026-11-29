// キー間の曲線と回転を、指定された tick とキー列だけから評価する。
#include "Cinematic/TimelineCurves.h"

#include "Math/Curves.h"
#include "Math/QuaternionUtils.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <type_traits>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        double ClampProgress(double u)
        {
            return std::isnan(u) || u <= 0.0 ? 0.0 : (std::min)(u, 1.0);
        }

        double BezierCoordinate(double p1, double p2, double s)
        {
            const double t = 1.0 - s;
            return 3.0 * t * t * s * p1 + 3.0 * t * s * s * p2 + s * s * s;
        }

        struct DoubleQuaternion
        {
            double x, y, z, w;

            double Dot(const DoubleQuaternion& other) const
            {
                return x * other.x + y * other.y + z * other.z + w * other.w;
            }

            bool Normalize()
            {
                const double length = std::sqrt(Dot(*this));
                if (length == 0.0)
                {
                    return false;
                }
                x /= length;
                y /= length;
                z /= length;
                w /= length;
                return true;
            }

            Math::Quaternion ToQuaternion() const
            {
                return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w)};
            }
        };

        float Mix(float a, float b, double w)
        {
            return static_cast<float>((1.0 - w) * a + w * b);
        }

        Math::Vector3 Mix(const Math::Vector3& a, const Math::Vector3& b, double w)
        {
            return {Mix(a.x, b.x, w), Mix(a.y, b.y, w), Mix(a.z, b.z, w)};
        }

        Math::Vector3 AsCurvePoint(float value)
        {
            return {value, 0.0f, 0.0f};
        }

        const Math::Vector3& AsCurvePoint(const Math::Vector3& value)
        {
            return value;
        }

        template <typename T>
        T SampleCatmullRom(const TimelineChannel<T>& channel, size_t i, double u)
        {
            const auto& keys = channel.Keys;
            const auto p1 = AsCurvePoint(keys[i].Value);
            const auto p2 = AsCurvePoint(keys[i + 1].Value);
            // 端の仮想制御点は、隣り合うキーを通る直線を区間の外まで延ばす。
            const auto p0 = i > 0 ? AsCurvePoint(keys[i - 1].Value) : Mix(p1, p2, -1.0);
            const auto p3 = i + 2 < keys.size() ? AsCurvePoint(keys[i + 2].Value) : Mix(p2, p1, -1.0);
            const auto point = Math::EvaluateCentripetalCatmullRom(p0, p1, p2, p3, static_cast<float>(u));
            if constexpr (std::is_same_v<T, float>)
            {
                return point.x;
            }
            else
            {
                return point;
            }
        }

        // 昇順の tick の差を整数のまま求め、符号境界のオーバーフローと double 変換時の桁落ちを防ぐ。
        double TickDistance(TimelineTick start, TimelineTick end)
        {
            return static_cast<double>(static_cast<uint64_t>(end) - static_cast<uint64_t>(start));
        }

        template <typename T>
        T SampleKeyValue(const T& value)
        {
            return value;
        }

        Math::Quaternion SampleKeyValue(const Math::Quaternion& value)
        {
            const float lengthSquared = Math::QuaternionUtils::LengthSquared(value);
            if (lengthSquared <= 0.0f || !std::isfinite(lengthSquared))
            {
                return Math::Quaternion::Identity;
            }
            const float length = std::sqrt(lengthSquared);
            if (length <= Math::Constants::EPSILON)
            {
                // 実数の四元数を掛けて長さだけを拡大し、Normalize の下限で回転が失われるのを防ぐ。
                const Math::Quaternion scale(0.0f, 0.0f, 0.0f, 1.0f / length);
                return Math::QuaternionUtils::Normalize(value * scale);
            }
            return Math::QuaternionUtils::Normalize(value);
        }

        template <typename T>
        T SampleChannel(const TimelineChannel<T>& channel, TimelineTick tick, const T& fallback)
        {
            const auto& keys = channel.Keys;
            if (keys.empty())
            {
                return fallback;
            }
            if (tick <= keys.front().Tick)
            {
                return SampleKeyValue(keys.front().Value);
            }
            if (tick >= keys.back().Tick)
            {
                return SampleKeyValue(keys.back().Value);
            }

            const auto right = std::upper_bound(keys.begin(), keys.end(), tick,
                [](TimelineTick time, const TimelineKey<T>& key) { return time < key.Tick; });
            const auto left = right - 1;
            if constexpr (std::is_same_v<T, bool>)
            {
                return left->Value;
            }
            else
            {
                if (tick == left->Tick || left->Interp == TimelineInterp::Step)
                {
                    return SampleKeyValue(left->Value);
                }
                const double u = TickDistance(left->Tick, tick) / TickDistance(left->Tick, right->Tick);
                double weight = u;
                switch (left->Interp)
                {
                case TimelineInterp::Ease:
                    weight = EvaluateTimelineEase(left->Ease, u);
                    break;
                case TimelineInterp::Bezier:
                    weight = EvaluateTimelineBezierProgress(left->TangentOut, right->TangentIn, u);
                    break;
                case TimelineInterp::CatmullRom:
                    if constexpr (!std::is_same_v<T, Math::Quaternion>)
                    {
                        return SampleCatmullRom(channel, static_cast<size_t>(left - keys.begin()), u);
                    }
                    break;
                default:
                    break;
                }

                if constexpr (std::is_same_v<T, Math::Quaternion>)
                {
                    return SlerpTimelineShortest(SampleKeyValue(left->Value), SampleKeyValue(right->Value), weight);
                }
                else
                {
                    return Mix(left->Value, right->Value, weight);
                }
            }
        }
    }

    double EvaluateTimelineEase(TimelineEase ease, double u)
    {
        u = ClampProgress(u);
        if (u == 0.0 || u == 1.0)
        {
            return u;
        }

        const double t = 1.0 - u;
        switch (ease)
        {
        case TimelineEase::InQuad:
            return u * u;
        case TimelineEase::OutQuad:
            return 1.0 - t * t;
        case TimelineEase::InOutQuad:
            return u < 0.5 ? 2.0 * u * u : 1.0 - 2.0 * t * t;
        case TimelineEase::InCubic:
            return u * u * u;
        case TimelineEase::OutCubic:
            return 1.0 - t * t * t;
        case TimelineEase::InOutCubic:
            return u < 0.5 ? 4.0 * u * u * u : 1.0 - 4.0 * t * t * t;
        case TimelineEase::InSine:
            return 1.0 - std::cos(u * std::numbers::pi / 2.0);
        case TimelineEase::OutSine:
            return std::sin(u * std::numbers::pi / 2.0);
        case TimelineEase::InOutSine:
            return (1.0 - std::cos(u * std::numbers::pi)) / 2.0;
        case TimelineEase::SmoothStep:
            return u * u * (3.0 - 2.0 * u);
        case TimelineEase::Linear:
        default:
            return u;
        }
    }

    double SolveTimelineBezierParameter(double x1, double x2, double x)
    {
        x = ClampProgress(x);
        if (x == 0.0 || x == 1.0)
        {
            return x;
        }

        const auto residual = [x1, x2, x](double s)
        {
            const double t = 1.0 - s;
            if (s < 0.25)
            {
                return BezierCoordinate(x1, x2, s) - x;
            }
            if (s > 0.75)
            {
                // 右端では 1 からの距離を比べ、小さな差を保つ。
                return (1.0 - x) - BezierCoordinate(1.0 - x2, 1.0 - x1, t);
            }
            // 制御点が (1, 0) のときの曲線 0.5 + 4(s - 0.5)³ を基準に、停留点付近での桁落ちを防ぐ。
            const double offset = s - 0.5;
            return ((0.5 - x) + 4.0 * offset * offset * offset) + 3.0 * s * t * (t * (x1 - 1.0) + s * x2);
        };

        double low = 0.0;
        double high = 1.0;
        double s = x;
        for (int step = 0; step < 8; ++step)
        {
            const double error = residual(s);
            if (error < 0.0)
            {
                low = s;
            }
            else
            {
                high = s;
            }

            const double t = 1.0 - s;
            const double slope = 3.0 * (t * t * x1 + 2.0 * t * s * (x2 - x1) + s * s * (1.0 - x2));
            if (std::abs(slope) >= 1e-12)
            {
                const double next = s - error / slope;
                if (low <= next && next <= high)
                {
                    s = next;
                    continue;
                }
            }
            s = (low + high) * 0.5;
        }

        constexpr double parameterTolerance = 1e-7;
        if (residual((std::max)(0.0, s - parameterTolerance)) <= 0.0 &&
            residual((std::min)(1.0, s + parameterTolerance)) >= 0.0)
        {
            return s;
        }

        for (int step = 0; step < 60 && high - low > 1e-9; ++step)
        {
            const double mid = (low + high) * 0.5;
            if (residual(mid) < 0.0)
            {
                low = mid;
            }
            else
            {
                high = mid;
            }
        }
        return (low + high) * 0.5;
    }

    double EvaluateTimelineBezierProgress(const TimelineBezierHandle& tangentOut,
                                          const TimelineBezierHandle& tangentIn, double u)
    {
        const double s = SolveTimelineBezierParameter(tangentOut.X, tangentIn.X, u);
        if (s == 0.0 || s == 1.0)
        {
            return s;
        }
        return BezierCoordinate(tangentOut.Y, tangentIn.Y, s);
    }

    Math::Quaternion SlerpTimelineShortest(const Math::Quaternion& a, const Math::Quaternion& b, double w)
    {
        DoubleQuaternion start{a.x, a.y, a.z, a.w};
        DoubleQuaternion end{b.x, b.y, b.z, b.w};
        if (!start.Normalize() || !end.Normalize())
        {
            return {};
        }

        double dot = start.Dot(end);
        if (dot < 0.0)
        {
            end = {-end.x, -end.y, -end.z, -end.w};
            dot = -dot;
        }
        if (w == 0.0)
        {
            return start.ToQuaternion();
        }
        if (w == 1.0)
        {
            return end.ToQuaternion();
        }

        double weightA = 1.0 - w;
        double weightB = w;
        if (dot <= 0.9995)
        {
            const double angle = std::acos(dot);
            const double sine = std::sin(angle);
            weightA = std::sin(weightA * angle) / sine;
            weightB = std::sin(weightB * angle) / sine;
        }
        DoubleQuaternion result{weightA * start.x + weightB * end.x, weightA * start.y + weightB * end.y,
                                weightA * start.z + weightB * end.z, weightA * start.w + weightB * end.w};
        return result.Normalize() ? result.ToQuaternion() : Math::Quaternion{};
    }

    float SampleTimelineChannel(const TimelineFloatChannel& channel, TimelineTick tick, float fallback)
    {
        return SampleChannel(channel, tick, fallback);
    }

    Math::Vector3 SampleTimelineChannel(const TimelineVector3Channel& channel, TimelineTick tick,
                                        const Math::Vector3& fallback)
    {
        return SampleChannel(channel, tick, fallback);
    }

    Math::Quaternion SampleTimelineChannel(const TimelineQuaternionChannel& channel, TimelineTick tick,
                                           const Math::Quaternion& fallback)
    {
        return SampleChannel(channel, tick, fallback);
    }

    bool SampleTimelineChannel(const TimelineBoolChannel& channel, TimelineTick tick, bool fallback)
    {
        return SampleChannel(channel, tick, fallback);
    }
}
