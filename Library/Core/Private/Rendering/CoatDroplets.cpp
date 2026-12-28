// 毛の表面から濡れやすい点を選び、骨と本体の動きから水滴の放出を計算する。
#include "Rendering/CoatDroplets.h"

#include "Animation/SkeletalPoseBounds.h"
#include "Math/MatrixUtils.h"
#include "Particle/VfxSimulationMath.h"
#include "Rendering/SkinnedMeshTypes.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using Math::Vector3;

        bool IsFinite(const Vector3& v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        double Length(const Vector3& v)
        {
            return std::sqrt(double(v.x) * v.x + double(v.y) * v.y + double(v.z) * v.z);
        }

        bool UnitVector(const Vector3& v, Vector3& out)
        {
            const double length = Length(v);
            if (length == 0.0 || !std::isfinite(length))
            {
                return false;
            }
            out = Vector3(float(v.x / length), float(v.y / length), float(v.z / length));
            return true;
        }

        Vector3 ReadVector(const float (&v)[3])
        {
            return Vector3(v[0], v[1], v[2]);
        }

        Skeletal::SkeletalVertex CopyVertex(const SkinnedMeshVertex& source)
        {
            Skeletal::SkeletalVertex vertex;
            vertex.Position = {source.Position[0], source.Position[1], source.Position[2]};
            vertex.Normal = {source.Normal[0], source.Normal[1], source.Normal[2]};
            vertex.TexCoord = {source.TexCoord[0], source.TexCoord[1]};
            for (size_t i = 0; i < 4; ++i)
            {
                vertex.JointIndices[i] = source.BoneIndices[i];
                vertex.JointWeights[i] = source.BoneWeights[i];
            }
            return vertex;
        }

        float OrientationSign(double value)
        {
            if (!std::isfinite(value) || value == 0.0)
            {
                return 0.0f;
            }
            return value < 0.0 ? -1.0f : 1.0f;
        }

        float WorldOrientation(const Math::Matrix4x4& m)
        {
            const double determinant =
                double(m.m00) * (double(m.m11) * m.m22 - double(m.m12) * m.m21) -
                double(m.m01) * (double(m.m10) * m.m22 - double(m.m12) * m.m20) +
                double(m.m02) * (double(m.m10) * m.m21 - double(m.m11) * m.m20);
            return OrientationSign(determinant);
        }

        struct Candidate
        {
            size_t SampleIndex;
            float Susceptibility;
            float FaceSign;
        };

        bool GetFaceSign(const Skeletal::SurfaceSampleRecord& sample,
                         Container::Span<const SkinnedMeshVertex> vertices, float& sign)
        {
            if (!Skeletal::IsValidSurfaceSampleRecord(sample, static_cast<uint32_t>(vertices.size())))
            {
                return false;
            }
            uint32_t i, j, k;
            Skeletal::UnpackSurfaceSampleVertexIndices(sample, i, j, k);
            const Vector3 a = ReadVector(vertices[i].Position);
            const Vector3 face = Vector3::Cross(ReadVector(vertices[j].Position) - a,
                                                 ReadVector(vertices[k].Position) - a);
            if (!IsFinite(face) || face == Vector3::Zero)
            {
                return false;
            }
            float b0, b1, b2;
            Skeletal::UnpackSurfaceSampleBarycentrics(sample, b0, b1, b2);
            const Vector3 normal = ReadVector(vertices[i].Normal) * b0 + ReadVector(vertices[j].Normal) * b1 +
                                   ReadVector(vertices[k].Normal) * b2;
            sign = OrientationSign(Vector3::Dot(face, normal));
            return IsFinite(normal);
        }
    } // namespace

    void SelectCoatDropletPoints(Container::Span<const Skeletal::SurfaceSampleRecord> samples,
                                 Container::Span<const SkinnedMeshVertex> vertices,
                                 Container::Span<const float> susceptibility, uint32_t pointCount,
                                 Container::VariableArray<CoatDropletSurfacePoint>& outPoints)
    {
        outPoints.clear();
        if (pointCount == 0 || samples.size() != susceptibility.size() || vertices.size() > UINT32_MAX)
        {
            return;
        }

        // 全標本の頂点を複製せず、選ぶ候補の番号と係数だけを残す。
        Container::VariableArray<Candidate> candidates;
        candidates.reserve(samples.size());
        double sum = 0.0;
        size_t validCount = 0;
        for (size_t i = 0; i < samples.size(); ++i)
        {
            const float s = susceptibility[i];
            float sign;
            if (!std::isfinite(s) || s < 0.0f || !GetFaceSign(samples[i], vertices, sign))
            {
                continue;
            }
            ++validCount;
            if (s > 0.0f)
            {
                const float weight = std::min(s, 1.0f);
                sum += weight;
                candidates.push_back({i, weight, sign});
            }
        }
        if (candidates.empty())
        {
            return;
        }

        const bool bResample = candidates.size() > pointCount;
        const size_t count = std::min<size_t>(candidates.size(), pointCount);
        const double mean = sum / static_cast<double>(validCount);
        outPoints.reserve(count);
        size_t index = 0;
        double cumulative = candidates[0].Susceptibility;
        for (size_t j = 0; j < count; ++j)
        {
            if (bResample)
            {
                const double target = (static_cast<double>(j) + 0.5) * sum / pointCount;
                while (cumulative <= target && index + 1 < candidates.size())
                {
                    cumulative += candidates[++index].Susceptibility;
                }
            }
            const Candidate& candidate = candidates[bResample ? index : j];
            const auto& sample = samples[candidate.SampleIndex];
            auto& point = outPoints.emplace_back();
            uint32_t indices[3];
            Skeletal::UnpackSurfaceSampleVertexIndices(sample, indices[0], indices[1], indices[2]);
            for (size_t corner = 0; corner < 3; ++corner)
            {
                point.Vertices[corner] = CopyVertex(vertices[indices[corner]]);
            }
            auto& b = point.Barycentrics;
            Skeletal::UnpackSurfaceSampleBarycentrics(sample, b[0], b[1], b[2]);
            point.FaceSign = candidate.FaceSign;
            point.Weight = bResample ? mean : candidate.Susceptibility;
        }
    }

    bool EvaluateCoatDropletPoints(Container::Span<const CoatDropletSurfacePoint> points,
                                   Container::Span<const Math::Matrix4x4> palette,
                                   const Math::Matrix4x4& ownerWorld, double deltaSeconds,
                                   bool bHasPreviousPositions,
                                   Container::VariableArray<CoatDropletPointState>& inOutStates)
    {
        const bool bUseHistory = bHasPreviousPositions && inOutStates.size() == points.size() &&
                                 std::isfinite(deltaSeconds) && deltaSeconds > 0.0;
        inOutStates.resize(points.size());
        const float worldSign = WorldOrientation(ownerWorld);
        for (size_t i = 0; i < points.size(); ++i)
        {
            const auto& point = points[i];
            const Vector3 a = Animation::SkinPosition(point.Vertices[0], palette);
            const Vector3 b = Animation::SkinPosition(point.Vertices[1], palette);
            const Vector3 c = Animation::SkinPosition(point.Vertices[2], palette);
            const auto& weights = point.Barycentrics;
            const Vector3 local = a * weights[0] + b * weights[1] + c * weights[2];
            CoatDropletPointState state;
            state.Position = Math::MatrixUtils::TransformPointRowVector(ownerWorld, local);
            if (!IsFinite(state.Position))
            {
                inOutStates.clear();
                return false;
            }
            if (bUseHistory)
            {
                const Vector3 delta = state.Position - inOutStates[i].Position;
                state.Velocity = Vector3(float(delta.x / deltaSeconds), float(delta.y / deltaSeconds),
                                         float(delta.z / deltaSeconds));
            }

            // ワールド空間の辺の外積は鏡映で向きが逆になる。
            const Vector3 wa = Math::MatrixUtils::TransformPointRowVector(ownerWorld, a);
            const Vector3 wb = Math::MatrixUtils::TransformPointRowVector(ownerWorld, b);
            const Vector3 wc = Math::MatrixUtils::TransformPointRowVector(ownerWorld, c);
            const Vector3 face = Vector3::Cross(wb - wa, wc - wa);
            state.bNormalValid = UnitVector(face * (point.FaceSign * worldSign), state.Normal);
            inOutStates[i] = state;
        }
        return true;
    }

    namespace
    {
        bool IsNonnegative(float value)
        {
            return std::isfinite(value) && value >= 0.0f;
        }

        bool IsValidTuning(const CoatDropletTuning& t)
        {
            return IsNonnegative(t.Gain) && IsNonnegative(t.SpeedThreshold) && IsNonnegative(t.SpeedExponent) &&
                   IsNonnegative(t.ShakeRate) && IsNonnegative(t.NormalSpeedMin) &&
                   std::isfinite(t.NormalSpeedMax) && t.NormalSpeedMax >= t.NormalSpeedMin &&
                   IsNonnegative(t.ConeAngleDegrees) && t.ConeAngleDegrees < 90.0f &&
                   IsNonnegative(t.SizeMin) && std::isfinite(t.SizeMax) && t.SizeMax >= t.SizeMin;
        }

        uint32_t MakeSeed(uint64_t componentId, uint64_t frame)
        {
            using Particle::VfxPcgHash;
            uint32_t seed = VfxPcgHash(static_cast<uint32_t>(componentId));
            seed = VfxPcgHash(seed ^ static_cast<uint32_t>(componentId >> 32));
            seed = VfxPcgHash(seed ^ static_cast<uint32_t>(frame));
            seed = VfxPcgHash(seed ^ static_cast<uint32_t>(frame >> 32));
            return seed == 0 ? 0xA341316Cu : seed;
        }

        uint32_t NextRandom(uint32_t& state)
        {
            state ^= state << 13u;
            state ^= state >> 17u;
            state ^= state << 5u;
            return state;
        }

        float NextUnitFloat(uint32_t& state)
        {
            return Particle::VfxHashToUnitFloat(NextRandom(state));
        }

        uint32_t SamplePoisson(double mean, uint32_t remaining, uint32_t& random)
        {
            // 発生間隔を指数分布から引く。期待値が大きくても残りの枠を超えて数えない。
            const double limit = std::min(mean, static_cast<double>(remaining));
            double elapsed = 0.0;
            uint32_t count = 0;
            while (count < remaining)
            {
                elapsed -= std::log1p(-double(NextUnitFloat(random)));
                if (elapsed >= limit)
                {
                    break;
                }
                ++count;
            }
            return count;
        }

        Vector3 LaunchVelocity(const CoatDropletTuning& tuning, const Vector3& velocity, const Vector3& normal,
                               double coneSlope, uint32_t& random)
        {
            const Vector3 axis = std::abs(normal.y) < 0.9f ? Vector3::UnitY : Vector3::UnitX;
            const Vector3 tangent = Vector3::Cross(normal, axis).Normalized();
            const Vector3 bitangent = Vector3::Cross(normal, tangent);
            const float speed = std::lerp(tuning.NormalSpeedMin, tuning.NormalSpeedMax, NextUnitFloat(random));
            // 円板の面積が半径の二乗に比例するので、一様乱数の平方根で半径を決める。
            const double radius = speed * coneSlope * std::sqrt(double(NextUnitFloat(random)));
            const double angle = 2.0 * std::numbers::pi * NextUnitFloat(random);
            return velocity + normal * speed + tangent * float(radius * std::cos(angle)) +
                   bitangent * float(radius * std::sin(angle));
        }
    } // namespace

    uint32_t CoatDropletPlanner::Plan(const CoatDropletTuning& tuning, const CoatDropletPlanInput& input,
                                      Container::VariableArray<DropletEmitRequest>& outRequests)
    {
        outRequests.clear();
        if (!IsValidTuning(tuning) || !std::isfinite(input.Wetness) || input.Wetness <= 0.0 ||
            !std::isfinite(input.DeltaSeconds) || input.DeltaSeconds <= 0.0 || std::isnan(input.ShakeSeconds) ||
            input.States.empty() || input.States.size() != input.Points.size() || input.LiveCount >= tuning.MaxLive ||
            tuning.MaxPerFrame == 0)
        {
            return 0;
        }

        const uint32_t budget = std::min(tuning.MaxPerFrame, tuning.MaxLive - input.LiveCount);
        const double shake = tuning.ShakeRate * std::clamp(input.ShakeSeconds, 0.0, input.DeltaSeconds);
        const double coneSlope = std::tan(tuning.ConeAngleDegrees * (std::numbers::pi / 180.0));
        uint32_t random = MakeSeed(input.ComponentId, input.Frame);
        const size_t count = input.States.size();
        const size_t start = NextRandom(random) % count;
        uint32_t total = 0;
        for (size_t offset = 0; offset < count && total < budget; ++offset)
        {
            const size_t i = (start + offset) % count;
            const auto& state = input.States[i];
            const double weight = input.Points[i].Weight;
            Vector3 normal;
            if (!state.bNormalValid || !IsFinite(state.Position) || !IsFinite(state.Velocity) ||
                !std::isfinite(weight) || weight <= 0.0 || !UnitVector(state.Normal, normal))
            {
                continue;
            }

            const double excess = Length(state.Velocity) - tuning.SpeedThreshold;
            double motion = 0.0;
            if (excess > 0.0 && tuning.Gain > 0.0f)
            {
                motion = tuning.Gain * std::pow(excess, double(tuning.SpeedExponent)) * input.DeltaSeconds;
            }
            const double mean = input.Wetness * weight * (motion + shake);
            if (!(mean > 0.0))
            {
                continue;
            }
            const uint32_t emitted = SamplePoisson(mean, budget - total, random);
            if (emitted == 0)
            {
                continue;
            }

            const Vector3 velocity = LaunchVelocity(tuning, state.Velocity, normal, coneSlope, random);
            if (!IsFinite(velocity))
            {
                continue;
            }
            const float size = std::lerp(tuning.SizeMin, tuning.SizeMax, NextUnitFloat(random));
            outRequests.push_back({state.Position, velocity, normal, emitted, size});
            total += emitted;
        }
        return total;
    }

    void CoatDropletLiveLedger::Expire(double nowSeconds)
    {
        // 時刻の前後や寿命の違いで、追加した順に消えるとは限らない。
        auto expired = [this, nowSeconds](const Entry& entry)
        {
            if (entry.ExpirySeconds <= nowSeconds)
            {
                m_LiveCount -= entry.Count;
                return true;
            }
            return false;
        };
        m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(), expired), m_Entries.end());
    }

    void CoatDropletLiveLedger::Add(double expirySeconds, uint32_t count)
    {
        if (count > 0 && std::isfinite(expirySeconds))
        {
            m_Entries.push_back({expirySeconds, count});
            m_LiveCount += count;
        }
    }

    uint32_t CoatDropletLiveLedger::GetLiveCount() const
    {
        return static_cast<uint32_t>(std::min<uint64_t>(m_LiveCount, UINT32_MAX));
    }

    void CoatDropletLiveLedger::Clear()
    {
        m_Entries.clear();
        m_LiveCount = 0;
    }
} // namespace NorvesLib::Core::Rendering
