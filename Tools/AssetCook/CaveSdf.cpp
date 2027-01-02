// 通路、部屋、入口、柱を組み合わせ、洞窟の範囲と各位置の距離と勾配を求める。
#include "CaveSdf.h"

#include "Random/RandomHash.h"
#include "TerrainLayers/TerrainSpecInput.h"

#include <algorithm>
#include <cfloat>
#include <utility>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        // 丸め誤差で床に触れた柱の端を空洞の中と判定しないようにする。
        constexpr double PillarContactToleranceM = 1e-6;
        constexpr double MaxShiftLength = 1e-9;
        // 調べる点をずらしたときに、L で割る前の値が変わってよい量の上限。
        constexpr double MaxShiftChangeM = 1e-6;

        // 通路を直接ずらすと探索の誤差に埋もれるため、同じ向きに選んだ勾配で距離を補正する。
        CaveFieldSample ShiftSample(CaveFieldSample sample, const CaveVector3& shift)
        {
            sample.Distance += CaveDot(sample.Gradient, shift);
            return sample;
        }

        CaveVector3 Position(const Core::Container::FixedArray<double, 3>& v)
        {
            return {v[0], v[1], v[2]};
        }

        CaveFieldSample Negate(const CaveFieldSample& sample)
        {
            return {-sample.Distance, -sample.Gradient};
        }

        void Include(CaveBounds& bounds, const CaveVector3& center, const CaveVector3& extent)
        {
            const auto low = center - extent;
            const auto high = center + extent;
            bounds.Min = {std::min(bounds.Min.X, low.X), std::min(bounds.Min.Y, low.Y), std::min(bounds.Min.Z, low.Z)};
            bounds.Max = {std::max(bounds.Max.X, high.X), std::max(bounds.Max.Y, high.Y), std::max(bounds.Max.Z, high.Z)};
        }

        void Include(CaveBounds& bounds, const CaveSweepPoint& point)
        {
            Include(bounds, point.Center, {point.RadiusHorizontal, point.RadiusVertical, point.RadiusHorizontal});
        }

        CaveMouthFrame MouthFrame(const CaveMouthSpec& mouth)
        {
            double sy, cy, sp, cp;
            CaveSinCosDegrees(mouth.YawDegrees, sy, cy);
            CaveSinCosDegrees(mouth.PitchDegrees, sp, cp);
            return {Position(mouth.PositionM), {cp * sy, sp, cp * cy}, {cy, 0.0, -sy}, {-sp * sy, cp, -sp * cy},
                    mouth.RadiusHorizontalM, mouth.RadiusVerticalM};
        }
    } // namespace

    void CaveSdf::PrepareOffsets(const CaveSpec& spec)
    {
        m_FloorScale = spec.FloorRoughnessScale;
        const auto& rough = spec.Roughness;
        if (rough.AmplitudeM > 0.0)
        {
            double sum = 0.0;
            double weight = 1.0;
            double wavelength = rough.WavelengthM;
            for (uint32_t i = 0; i < rough.Octaves && weight > 0.0; ++i)
            {
                m_Octaves.push_back({weight, wavelength, Random::NvHashCombine(spec.Seed, i)});
                sum += weight;
                weight *= rough.Gain;
                wavelength *= 0.5;
            }
            for (auto& octave : m_Octaves)
            {
                octave.Amplitude = rough.AmplitudeM * octave.Amplitude / sum;
                m_SlopeLimit += octave.Amplitude * CaveNoiseSlopeLimit / octave.Wavelength;
            }
        }
        m_Strata = spec.Strata;
        if (m_Strata.DepthM > 0.0)
        {
            // 凹凸の段階は 0〜7。段階数を変えても地層の模様は変えない。
            m_StrataSeed = Random::NvHashCombine(spec.Seed, 8);
            m_SlopeLimit += m_Strata.DepthM * CaveStrataSlopeLimit / (m_Strata.EdgeRatio * m_Strata.ThicknessM);
        }
        // 地層の段が急だと、わずかなずれでも値が大きく変わり、離れた面の勾配を選んでしまう。
        m_ShiftLength = std::min(MaxShiftLength, MaxShiftChangeM / m_SlopeLimit);
    }

    bool CaveSdf::Build(const CaveSpec& spec, Core::Container::AnsiString& outError)
    {
        CaveSdf next;
        next.m_Blend = spec.BlendM;
        next.PrepareOffsets(spec);
        auto& bounds = next.m_Bounds;
        bounds.Min = {DBL_MAX, DBL_MAX, DBL_MAX};
        bounds.Max = -bounds.Min;

        for (const auto& tunnel : spec.Tunnels)
        {
            auto& sweep = next.m_Tunnels.emplace_back();
            sweep.FloorFlatness = tunnel.FloorFlatness;
            sweep.Points.reserve(tunnel.Points.size());
            for (const auto& point : tunnel.Points)
            {
                sweep.Points.push_back({Position(point.PositionM), point.RadiusHorizontalM, point.RadiusVerticalM});
                Include(bounds, sweep.Points.back());
            }
        }

        for (const auto& room : spec.Rooms)
        {
            const auto center = Position(room.CenterM);
            const auto half = Position(room.HalfExtentsM);
            double s, c;
            CaveSinCosDegrees(room.YawDegrees, s, c);
            next.m_Rooms.push_back({room.Shape, center, half, room.CornerRadiusM,
                                    center.Y - half.Y * (1.0 - room.FloorFlatness), s, c});
            const auto extent = [&](double x, double z)
            {
                return room.Shape == CaveRoomShape::Ellipsoid ? std::sqrt(x * x + z * z) : std::abs(x) + std::abs(z);
            };
            Include(bounds, center, {extent(half.X * c, half.Z * s), half.Y, extent(half.X * s, half.Z * c)});
        }

        for (size_t i = 0; i < spec.Mouths.size(); ++i)
        {
            const auto& mouth = spec.Mouths[i];
            const auto frame = MouthFrame(mouth);
            const auto inner = frame.Position - frame.Outward * mouth.InnerLengthM;
            const auto outer = frame.Position + frame.Outward * mouth.OuterLengthM;
            if (next.SampleCavity(inner, next.WallOffset(inner), false, false).Distance >= 0.0)
            {
                return FailCaveSpec(spec.SpecPath, TerrainSpecInput::IndexedField("mouths", i) + ".inner_length_m",
                                    "入口が通路にも部屋にもつながっていません。内側の端が通路か部屋の中に入るように長さを調整してください。", outError);
            }
            next.m_Mouths.push_back(frame);
            auto& sweep = next.m_MouthSweeps.emplace_back();
            sweep.FloorFlatness = mouth.FloorFlatness;
            sweep.Points.push_back({inner, frame.RadiusHorizontal, frame.RadiusVertical});
            sweep.Points.push_back({outer, frame.RadiusHorizontal, frame.RadiusVertical});
            Include(bounds, sweep.Points.front());
            Include(bounds, sweep.Points.back());
        }

        for (size_t i = 0; i < spec.Pillars.size(); ++i)
        {
            auto& sweep = next.m_Pillars.emplace_back();
            sweep.FloorFlatness = -1.0;
            const auto& points = spec.Pillars[i].Points;
            sweep.Points.reserve(points.size());
            for (const auto& point : points)
            {
                sweep.Points.push_back({Position(point.PositionM), point.RadiusM, point.RadiusM});
            }
            const auto inside = [&](const CaveVector3& p)
            {
                return next.SampleCavity(p, next.WallOffset(p), true, false).Distance < -PillarContactToleranceM;
            };
            if (sweep.Points.empty() || (inside(sweep.Points.front().Center) && inside(sweep.Points.back().Center)))
            {
                return FailCaveSpec(spec.SpecPath, TerrainSpecInput::IndexedField("pillars", i) + ".points",
                                    "柱の両端が空洞の中にあり、柱が宙に浮きます。少なくとも一方の端を岩まで延ばしてください。", outError);
            }
        }

        // 柱を引いても空洞は広がらない。調べる点をずらしても箱の面で値が正になるようにする。
        const double margin = GetCaveMaxWallOffsetM(spec) + spec.BlendM + 2.0 * MaxShiftLength;
        const CaveVector3 padding{margin, margin, margin};
        bounds.Min = bounds.Min - padding;
        bounds.Max = bounds.Max + padding;
        *this = std::move(next);
        outError.clear();
        return true;
    }

    CaveFieldSample CaveSdf::WallOffset(const CaveVector3& p) const
    {
        CaveFieldSample result;
        const auto add = [&](const CaveFieldSample& sample, double scale)
        {
            result.Distance += sample.Distance * scale;
            result.Gradient = result.Gradient + sample.Gradient * scale;
        };
        for (const auto& octave : m_Octaves)
        {
            if (octave.Amplitude > 0.0)
            {
                add(SampleCaveNoise(p, octave.Wavelength, octave.Seed), octave.Amplitude);
            }
        }
        if (m_Strata.DepthM > 0.0)
        {
            add(SampleCaveStrata(p.Y, m_Strata.ThicknessM, m_Strata.EdgeRatio, m_StrataSeed), m_Strata.DepthM);
        }
        return result;
    }

    CaveFieldSample CaveSdf::Room::Sample(const CaveVector3& p, const CaveFieldSample& wall, const CaveFieldSample& floor) const
    {
        const auto d = p - Center;
        const CaveVector3 local{CosYaw * d.X - SinYaw * d.Z, d.Y, SinYaw * d.X + CosYaw * d.Z};
        const auto shape = Shape == CaveRoomShape::Ellipsoid ? SampleCaveEllipsoid(local, HalfExtents)
                                                             : SampleCaveRoundedBox(local, HalfExtents, CornerRadius);
        const double floorDistance = FloorY - p.Y + floor.Distance;
        const double wallDistance = shape.Distance + wall.Distance;
        if (floorDistance >= wallDistance)
        {
            return {floorDistance, floor.Gradient - CaveVector3{0, 1, 0}};
        }
        const auto& g = shape.Gradient;
        const CaveVector3 normal{CosYaw * g.X + SinYaw * g.Z, g.Y, -SinYaw * g.X + CosYaw * g.Z};
        return {wallDistance, normal + wall.Gradient};
    }

    CaveFieldSample CaveSdf::SampleCavity(const CaveVector3& p, const CaveFieldSample& wall,
                                          bool bIncludeMouths, bool bShift) const
    {
        const CaveFieldSample floor{wall.Distance * m_FloorScale, wall.Gradient * m_FloorScale};
        CaveFieldSample result{DBL_MAX, {}};
        const auto join = [&](const CaveFieldSample& shape)
        {
            result = result.Distance == DBL_MAX ? shape : CaveSmoothUnion(result, shape, m_Blend);
        };
        const CaveVector3 shift = SweepDirection * m_ShiftLength;
        // ずらす前の距離で区間を飛ばすため、壁の出入りを含む変化量を見込む。
        const double margin = m_ShiftLength * m_SlopeLimit;
        const auto joinSweep = [&](const Sweep& sweep)
        {
            CaveFieldSample shape;
            if (SampleCaveSweep(sweep.Points, sweep.FloorFlatness, p, wall, floor, result.Distance + m_Blend + margin, shape))
            {
                join(bShift ? ShiftSample(shape, shift) : shape);
            }
        };
        for (const auto& tunnel : m_Tunnels)
        {
            joinSweep(tunnel);
        }
        const auto roomPoint = bShift ? p + shift : p;
        const auto roomWall = bShift ? ShiftSample(wall, shift) : wall;
        const auto roomFloor = bShift ? ShiftSample(floor, shift) : floor;
        for (const auto& room : m_Rooms)
        {
            join(room.Sample(roomPoint, roomWall, roomFloor));
        }
        if (bIncludeMouths)
        {
            for (const auto& mouth : m_MouthSweeps)
            {
                joinSweep(mouth);
            }
        }
        return result;
    }

    CaveFieldSample CaveSdf::Sample(const CaveVector3& p) const
    {
        const auto wall = WallOffset(p);
        auto result = SampleCavity(p, wall, true, true);
        const CaveVector3 shift = SweepDirection * m_ShiftLength;
        const double margin = m_ShiftLength * m_SlopeLimit;
        for (const auto& pillar : m_Pillars)
        {
            CaveFieldSample shape;
            if (SampleCaveSweep(pillar.Points, pillar.FloorFlatness, p, Negate(wall), {},
                                m_Blend - result.Distance + margin, shape))
            {
                result = CaveSmoothIntersection(result, Negate(ShiftSample(shape, shift)), m_Blend);
            }
        }
        // 各形の勾配は長さ 1 以下。出入りの勾配の上限を足した L は、合成で勾配を
        // 選ぶか加重平均しても超えない。L で割ると、面を動かさずに傾きを 1 以下にできる。
        const auto& g = result.Gradient;
        return {result.Distance / m_SlopeLimit, {g.X / m_SlopeLimit, g.Y / m_SlopeLimit, g.Z / m_SlopeLimit}};
    }

    double CaveSdf::Evaluate(const CaveVector3& p) const
    {
        return Sample(p).Distance;
    }

    const CaveBounds& CaveSdf::GetBounds() const
    {
        return m_Bounds;
    }

    double CaveSdf::GetSlopeLimit() const
    {
        return m_SlopeLimit;
    }

    Core::Container::Span<const CaveMouthFrame> CaveSdf::GetMouths() const
    {
        return m_Mouths;
    }
} // namespace NorvesLib::Tools::AssetCook
