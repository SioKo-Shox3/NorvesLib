#include "Math/IsoSurface.h"

#include "IsoSurfaceCell.h"
#include "Thread/JobSystem.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Math
{
namespace
{
    using namespace IsoSurfaceDetail;
    using Core::Container::FixedArray;
    using Core::Container::VariableArray;
    using Error = EIsoSurfaceError;

    double Component(const Vector3& v, int axis)
    {
        return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
    }

    Vector3 ToVector(const CellPoint& p)
    {
        return {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
    }

    CellPoint Unit(const CellPoint& n)
    {
        const double length = std::hypot(n[0], n[1], n[2]);
        if (length == 0.0 || !std::isfinite(length))
        {
            return {0.0, 0.0, 0.0};
        }
        return {n[0] / length, n[1] / length, n[2] / length};
    }

    // 交点 1 個から作る三角形は 2～8 枚。大きな格子では、交点の確保前にも下限を調べる。
    Error CheckOutputSize(const IsoSurfaceGrid& grid, float iso)
    {
        if (grid.Values.size() <= UINT32_MAX / (3 * 8 * 3))
        {
            return Error::None;
        }
        size_t crossings = 0;
        size_t boundary = 0;
        const size_t row = grid.CountX;
        const size_t plane = row * grid.CountY;
        for (size_t z = 0; z < grid.CountZ; ++z)
        {
            const bool bEndZ = z == 0 || z + 1 == grid.CountZ;
            for (size_t y = 0; y < grid.CountY; ++y)
            {
                const bool bEndY = y == 0 || y + 1 == grid.CountY;
                for (size_t x = 0; x < grid.CountX; ++x)
                {
                    const bool bEndX = x == 0 || x + 1 == grid.CountX;
                    const size_t i = z * plane + y * row + x;
                    const bool bInside = grid.Values[i] < iso;
                    const bool bX = x + 1 < row && (grid.Values[i + 1] < iso) != bInside;
                    const bool bY = y + 1 < grid.CountY && (grid.Values[i + row] < iso) != bInside;
                    const bool bZ = z + 1 < grid.CountZ && (grid.Values[i + plane] < iso) != bInside;
                    crossings += bX + bY + bZ;
                    boundary += (bX && (bEndY || bEndZ)) + (bY && (bEndX || bEndZ)) + (bZ && (bEndX || bEndY));
                }
                // 縁の輪では交点と面の頂点が交互に並ぶ。
                if (boundary > UINT32_MAX / 2)
                {
                    return Error::VertexCountOverflow;
                }
            }
        }
        return crossings > UINT32_MAX / 6 ? Error::IndexCountOverflow : Error::None;
    }

    IsoSurfaceResult Validate(const IsoSurfaceGrid& grid, const IsoSurfaceField& field, const IsoSurfaceSettings& s)
    {
        if (grid.CountX < 2 || grid.CountY < 2 || grid.CountZ < 2)
        {
            return {Error::InvalidDimensions};
        }
        if (grid.CountX > SIZE_MAX / grid.CountY || grid.CountX * grid.CountY > SIZE_MAX / grid.CountZ)
        {
            return {Error::SampleCountOverflow};
        }
        if (!grid.Values.data() || grid.Values.size() != grid.CountX * grid.CountY * grid.CountZ)
        {
            return {Error::SampleCountMismatch};
        }
        if (!std::isfinite(grid.CellSize) || grid.CellSize <= 0.0f)
        {
            return {Error::InvalidCellSize};
        }
        if (!std::isfinite(s.IsoValue))
        {
            return {Error::NonFiniteIsoValue};
        }
        if (!(s.Inset > 0.0f && s.Inset <= 0.25f))
        {
            return {Error::InvalidInset};
        }
        if (!(s.FeatureThreshold >= 0.0 && s.FeatureThreshold <= 1.0))
        {
            return {Error::InvalidFeatureThreshold};
        }
        if (s.RefinementSteps < 0)
        {
            return {Error::InvalidRefinementSteps};
        }
        if (s.LayersPerBand < 1)
        {
            return {Error::InvalidLayersPerBand};
        }
        if (!field.Gradient)
        {
            return {Error::MissingGradient};
        }

        const size_t counts[] = {grid.CountX, grid.CountY, grid.CountZ};
        float largest = 0.0f;
        for (int axis = 0; axis < 3; ++axis)
        {
            const double start = Component(grid.Origin, axis);
            if (!std::isfinite(start))
            {
                return {Error::NonFiniteOrigin};
            }
            const double end = start + static_cast<double>(counts[axis] - 1) * grid.CellSize;
            if (end > std::numeric_limits<float>::max())
            {
                return {Error::InsufficientPrecision};
            }
            largest = std::max(largest, static_cast<float>(std::max(std::abs(start), std::abs(end))));
        }
        const double spacing = largest == std::numeric_limits<float>::max()
            ? largest - std::nextafter(largest, 0.0f)
            : std::nextafter(largest, std::numeric_limits<float>::infinity()) - largest;
        if (static_cast<double>(grid.CellSize) * s.Inset < 8.0 * spacing)
        {
            return {Error::InsufficientPrecision};
        }
        for (size_t i = 0; i < grid.Values.size(); ++i)
        {
            if (!std::isfinite(grid.Values[i]))
            {
                return {Error::NonFiniteSample, i};
            }
        }
        return {CheckOutputSize(grid, s.IsoValue)};
    }

    using Coord = FixedArray<size_t, 3>;
    constexpr uint32_t Missing = UINT32_MAX;

    // 辺の軸に続く 2 軸を x、y、z の巡回順に u、v とする。
    // +u から +v へ反時計回りに、偶数番は面、奇数番は升目の頂点。番号は各層の中で付ける。
    struct Crossing
    {
        size_t Sample;
        int Axis;
        double Fraction;
        CellPoint Gradient;
        FixedArray<uint32_t, 8> Ring = FixedArray<uint32_t, 8>(Missing);
        uint32_t Center = Missing;
        uint8_t IndexCount = 0; // 最大 8 枚分
        uint8_t OpposedCount = 0;
        bool bRebuild = false;
    };

    struct SampleEdges
    {
        uint32_t Index[3]{};
    };

    struct Face
    {
        Coord Base;
        int Axis;
        FaceSegments Lines;
    };

    struct Vertex
    {
        Vector3 Position;
        Vector3 Normal;
    };

    struct VertexSource
    {
        Vector3 Mean;
        size_t EdgeEnd;
    };

    struct Layer
    {
        VariableArray<Crossing> Crossings;
        VariableArray<Face> Faces;
        VariableArray<Vertex> Vertices;
        // 升目と面の頂点だけを頂点順に記録する。交点の配列はこの後増えない。
        VariableArray<VertexSource> Sources;
        VariableArray<Crossing*> VertexEdges;
        VariableArray<uint32_t> Revert;
        size_t VertexStart = 0;
        size_t IndexStart = 0;
        size_t IndexCount = 0;
        IsoSurfaceReport Report;
        IsoSurfaceResult Result;

        Core::Container::Span<Crossing* const> SourceEdges(size_t local) const
        {
            const size_t begin = local == 0 ? 0 : Sources[local - 1].EdgeEnd;
            return {VertexEdges.data() + begin, Sources[local].EdgeEnd - begin};
        }
    };

    // 境の線分を挟む 2 つの面頂点の間では、升目のある側だけをたどる。
    template<class Emit>
    void VisitFan(const Crossing& edge, Emit emit)
    {
        const auto& ring = edge.Ring;
        for (int i = 1; i < 8; i += 2)
        {
            if (ring[i] == Missing)
            {
                continue;
            }
            if (ring[i - 1] != Missing)
            {
                emit(i - 1, i);
            }
            emit(i, ring[(i + 1) % 8] == Missing ? (i + 2) % 8 : (i + 1) % 8);
        }
    }

    CellPoint Difference(const Vector3& a, const Vector3& b)
    {
        return {static_cast<double>(a.x) - b.x, static_cast<double>(a.y) - b.y, static_cast<double>(a.z) - b.z};
    }

    double Project(const CellPoint& a, const CellPoint& b, int axis)
    {
        const int u = (axis + 1) % 3;
        const int v = (axis + 2) % 3;
        return a[u] * b[v] - a[v] * b[u];
    }

    struct Diagonal
    {
        double MinArea;
        double Distance;
        double LengthSquared;
    };

    // a、b、c、d は出力位置から交点を引いたもの。対角線 ac のどちら側に原点があるかで使う三角形を決める。
    Diagonal Measure(const CellPoint& a, const CellPoint& b, const CellPoint& c, const CellPoint& d, int axis)
    {
        const double ab = Project(a, b, axis);
        const double bc = Project(b, c, axis);
        const double cd = Project(c, d, axis);
        const double da = Project(d, a, axis);
        const double ca = Project(c, a, axis);
        const double first = ab + bc + ca;
        const double second = cd + da - ca;
        const double area = std::min(first, second);
        if (area <= 0.0)
        {
            return {area, 0.0, 0.0};
        }
        // 投影した面積を重みに、辺の直線との交点までの軸方向の距離を求める。
        const double offset = ca >= 0.0 ? (bc * a[axis] + ca * b[axis] + ab * c[axis]) / first
                                       : (da * c[axis] - ca * d[axis] + cd * a[axis]) / second;
        double length = 0.0;
        for (int i = 0; i < 3; ++i)
        {
            length += (a[i] - c[i]) * (a[i] - c[i]);
        }
        return {area, std::abs(offset), length};
    }

    bool PreferSecond(const Diagonal& a, const Diagonal& b)
    {
        if (std::min(a.MinArea, b.MinArea) < 0.1 * std::max(a.MinArea, b.MinArea))
        {
            return b.MinArea > a.MinArea;
        }
        if (a.Distance != b.Distance)
        {
            return b.Distance < a.Distance;
        }
        return b.LengthSquared < a.LengthSquared;
    }

    class SurfaceBuilder
    {
    public:
        SurfaceBuilder(const IsoSurfaceGrid& grid, const IsoSurfaceField& field, const IsoSurfaceSettings& settings)
            : m_Grid(grid), m_Field(field), m_Settings(settings),
              m_Stride{1, grid.CountX, grid.CountX * grid.CountY},
              m_Last{grid.CountX - 1, grid.CountY - 1, grid.CountZ - 1},
              m_Edges(grid.Values.size()), m_Layers(grid.CountZ)
        {
        }

        IsoSurfaceResult Build(IsoSurfaceMesh& mesh);

    private:
        const IsoSurfaceGrid& m_Grid;
        const IsoSurfaceField& m_Field;
        const IsoSurfaceSettings& m_Settings;
        Coord m_Stride;
        Coord m_Last;
        VariableArray<SampleEdges> m_Edges; // 標本ごとに 12 バイト。交点の詳細は層ごとに別に持つ。
        VariableArray<Layer> m_Layers;

        size_t Index(const Coord& p) const
        {
            return p[0] + p[1] * m_Stride[1] + p[2] * m_Stride[2];
        }

        Coord Coordinates(size_t sample) const
        {
            return {sample % m_Grid.CountX, sample / m_Grid.CountX % m_Grid.CountY, sample / m_Stride[2]};
        }

        Vector3 Position(const Coord& base, const CellPoint& offset) const
        {
            CellPoint p;
            for (int i = 0; i < 3; ++i)
            {
                p[i] = Component(m_Grid.Origin, i) + (static_cast<double>(base[i]) + offset[i]) * m_Grid.CellSize;
            }
            return ToVector(p);
        }

        Crossing& Edge(const Coord& base, int axis)
        {
            return m_Layers[base[2]].Crossings[m_Edges[Index(base)].Index[axis]];
        }

        template<class Fn>
        IsoSurfaceResult ForLayers(Fn fn)
        {
            const size_t height = static_cast<size_t>(m_Settings.LayersPerBand);
            const size_t count = 1 + m_Last[2] / height;
            const auto run = [&](size_t band)
            {
                const size_t end = std::min(m_Grid.CountZ, (band + 1) * height);
                for (size_t z = band * height; z < end; ++z)
                {
                    fn(z, m_Layers[z]);
                }
            };
            if (m_Settings.Jobs)
            {
                m_Settings.Jobs->ParallelFor(count, 1, run);
            }
            else
            {
                for (size_t i = 0; i < count; ++i)
                {
                    run(i);
                }
            }
            for (const Layer& layer : m_Layers)
            {
                if (layer.Result.Error != Error::None)
                {
                    return layer.Result;
                }
            }
            return {};
        }

        double Refine(const Coord& base, int axis, double a, double b) const;
        void FindCrossings(size_t z, Layer& layer);
        void BuildCells(size_t z, Layer& layer);
        void AddCell(const Coord& base, const CellLoops& loops, Layer& layer);
        void AddFace(const Face& face, Layer& layer);
        void AddCenters(Layer& layer);

        const Layer& VertexLayer(size_t z, uint32_t vertex) const
        {
            // 辺の周りの頂点は、辺の始点と同じ層か一つ下の層にある。
            return m_Layers[z - (vertex < m_Layers[z].VertexStart)];
        }

        bool OpposesGradients(size_t z, const Crossing& edge, const CellPoint& normal,
                              Core::Container::Span<const uint32_t> vertices) const;
        void Triangulate(size_t z, Layer& layer, IsoSurfaceMesh& mesh, bool bMark) const;
    };

    double SurfaceBuilder::Refine(const Coord& base, int axis, double a, double b) const
    {
        const double iso = m_Settings.IsoValue;
        const double linear = (iso - a) / (b - a);
        if (!m_Field.Value || m_Settings.RefinementSteps == 0)
        {
            return linear;
        }
        const auto value = [&](double t)
        {
            CellPoint offset(0.0);
            offset[axis] = t;
            return m_Field.Value(Position(base, offset));
        };
        double low = 0.0;
        double high = 1.0;
        double left = value(low);
        double right = value(high);
        if (!std::isfinite(left) || !std::isfinite(right) || (left < iso) != (a < iso) || (right < iso) != (b < iso))
        {
            return linear;
        }
        for (int i = 0; i < m_Settings.RefinementSteps; ++i)
        {
            const double mid = (low + high) * 0.5;
            const double sample = value(mid);
            if (!std::isfinite(sample))
            {
                return linear;
            }
            if ((sample < iso) == (a < iso))
            {
                low = mid;
                left = sample;
            }
            else
            {
                high = mid;
                right = sample;
            }
        }
        return low + (high - low) * ((iso - left) / (right - left));
    }

    void SurfaceBuilder::FindCrossings(size_t z, Layer& layer)
    {
        const double inset = m_Settings.Inset;
        for (size_t y = 0; y < m_Grid.CountY; ++y)
        {
            for (size_t x = 0; x < m_Grid.CountX; ++x)
            {
                const Coord base{x, y, z};
                const size_t sample = Index(base);
                const float a = m_Grid.Values[sample];
                for (int axis = 0; axis < 3; ++axis)
                {
                    if (base[axis] == m_Last[axis])
                    {
                        continue;
                    }
                    const float b = m_Grid.Values[sample + m_Stride[axis]];
                    if ((a < m_Settings.IsoValue) == (b < m_Settings.IsoValue))
                    {
                        continue;
                    }
                    if (layer.Crossings.size() >= UINT32_MAX)
                    {
                        layer.Result = {Error::IndexCountOverflow, sample};
                        return;
                    }
                    const double t = std::clamp(Refine(base, axis, a, b), inset, 1.0 - inset);
                    CellPoint offset(0.0);
                    offset[axis] = t;
                    const Vector3 g = m_Field.Gradient(Position(base, offset));
                    m_Edges[sample].Index[axis] = static_cast<uint32_t>(layer.Crossings.size());
                    layer.Crossings.push_back({sample, axis, t, Unit({g.x, g.y, g.z})});
                }
            }
        }
    }

    // 交点を升目または面の左下を原点とする座標に移す。
    struct PlaneSet
    {
        CellPlane Planes[12];
        size_t Count = 0;
        CellPoint Sum{0.0, 0.0, 0.0};
        CellPoint Normal{0.0, 0.0, 0.0};

        void Add(const Crossing& edge, const Coord& start, const Coord& base)
        {
            CellPlane& plane = Planes[Count++];
            plane.Normal = edge.Gradient;
            for (int i = 0; i < 3; ++i)
            {
                plane.Position[i] = i == edge.Axis ? edge.Fraction : static_cast<double>(start[i] - base[i]);
                Sum[i] += plane.Position[i];
                Normal[i] += edge.Gradient[i];
            }
        }

        PointResult Solve(const IsoSurfaceSettings& settings, CellPoint& fallback, int axis = -1,
                          bool bMidpoint = false) const
        {
            CellPoint low(settings.Inset);
            CellPoint high(1.0 - settings.Inset);
            if (axis >= 0)
            {
                low[axis] = high[axis] = 0.0;
            }
            CellPoint mean;
            for (int i = 0; i < 3; ++i)
            {
                mean[i] = Sum[i] / static_cast<double>(Count);
                fallback[i] = std::clamp(mean[i], low[i], high[i]);
            }
            if (bMidpoint)
            {
                return {fallback};
            }
            return SolveCellPoint({Planes, Count}, mean, low, high, axis, settings.FeatureThreshold);
        }
    };

    void SurfaceBuilder::BuildCells(size_t z, Layer& layer)
    {
        if (z == m_Last[2])
        {
            return;
        }
        for (size_t y = 0; y < m_Last[1]; ++y)
        {
            for (size_t x = 0; x < m_Last[0]; ++x)
            {
                const Coord base{x, y, z};
                const size_t sample = Index(base);
                FixedArray<double, 8> values;
                int inside = 0;
                for (int i = 0; i < 8; ++i)
                {
                    const size_t offset = (i & 1) + ((i >> 1) & 1) * m_Stride[1] + (i >> 2) * m_Stride[2];
                    values[i] = m_Grid.Values[sample + offset];
                    inside += values[i] < m_Settings.IsoValue;
                }
                if (inside == 0 || inside == 8)
                {
                    continue;
                }
                const CellLoops loops = BuildCellLoops(values, m_Settings.IsoValue);
                if (layer.Vertices.size() > UINT32_MAX - static_cast<size_t>(loops.Count))
                {
                    layer.Result = {Error::VertexCountOverflow, sample};
                    return;
                }
                AddCell(base, loops, layer);
            }
        }
    }

    void SurfaceBuilder::AddCell(const Coord& base, const CellLoops& loops, Layer& layer)
    {
        ++layer.Report.ActiveCellCount;
        layer.Report.MultiLoopCellCount += loops.Count > 1;
        bool bClamped = false;
        bool bNoGradient = true;
        for (int loop = 0; loop < loops.Count; ++loop)
        {
            PlaneSet planes;
            for (int i = 0; i < 12; ++i)
            {
                if (loops.EdgeLoop[i] != loop)
                {
                    continue;
                }
                const int axis = i / 4;
                const int u = (axis + 1) % 3;
                const int v = (axis + 2) % 3;
                Coord start = base;
                start[std::min(u, v)] += i & 1;
                start[std::max(u, v)] += (i >> 1) & 1;
                Crossing& edge = Edge(start, axis);
                layer.VertexEdges.push_back(&edge);
                planes.Add(edge, start, base);
                const bool bPositiveU = start[u] == base[u];
                const bool bPositiveV = start[v] == base[v];
                const int slot = bPositiveV ? (bPositiveU ? 1 : 3) : (bPositiveU ? 7 : 5);
                edge.Ring[slot] = static_cast<uint32_t>(layer.Vertices.size());
            }
            CellPoint fallback;
            const PointResult point = planes.Solve(m_Settings, fallback);
            layer.Sources.push_back({Position(base, fallback), layer.VertexEdges.size()});
            bClamped |= point.bClamped;
            bNoGradient &= point.bNoPlanes;
            layer.Vertices.push_back({Position(base, point.Point), ToVector(Unit(planes.Normal))});
        }
        layer.Report.ClampedCellCount += bClamped;
        layer.Report.NoGradientCellCount += bNoGradient;

        // 内側の面は座標が大きい側の升目だけが登録する。最上層には升目がないので下から登録できる。
        for (int i = 0; i < 6; ++i)
        {
            const FaceSegments& lines = loops.Faces[i];
            const int axis = i / 2;
            Coord origin = base;
            origin[axis] += i & 1;
            if (lines.Count == 0 || ((i & 1) && origin[axis] != m_Last[axis]))
            {
                continue;
            }
            if (origin[axis] != 0 && origin[axis] != m_Last[axis])
            {
                if (lines.Count != 2 || loops.EdgeLoop[FaceEdgeToCellEdge(i, 0)] != loops.EdgeLoop[FaceEdgeToCellEdge(i, 1)])
                {
                    continue;
                }
            }
            m_Layers[origin[2]].Faces.push_back({origin, axis, lines});
        }
    }

    void SurfaceBuilder::AddFace(const Face& face, Layer& layer)
    {
        const int u = face.Axis == 0 ? 1 : 0;
        const int v = face.Axis == 2 ? 1 : 2;
        if (face.Base[face.Axis] != 0 && face.Base[face.Axis] != m_Last[face.Axis])
        {
            // 反対側でも 2 本が同じ輪なら、面の両端の平行な辺が同じ升目頂点を指す。
            Coord oppositeStart = face.Base;
            ++oppositeStart[v];
            const int nearSlot = (u + 1) % 3 == v ? 7 : 3;
            if (Edge(face.Base, u).Ring[nearSlot] != Edge(oppositeStart, u).Ring[5])
            {
                return;
            }
        }
        if (layer.Vertices.size() > UINT32_MAX - static_cast<size_t>(face.Lines.Count))
        {
            layer.Result = {Error::VertexCountOverflow, Index(face.Base)};
            return;
        }
        ++layer.Report.SplitFaceCount;
        for (int i = 0; i < face.Lines.Count; ++i)
        {
            const FaceSegment& line = face.Lines.Segments[i];
            PlaneSet planes;
            for (int id : {line.EdgeA, line.EdgeB})
            {
                const int axis = id < 2 ? u : v;
                const int other = id < 2 ? v : u;
                Coord start = face.Base;
                start[other] += id & 1;
                Crossing& edge = Edge(start, axis);
                const int slot = ((axis + 1) % 3 == other ? 0 : 2) + 4 * (id & 1);
                edge.Ring[slot] = static_cast<uint32_t>(layer.Vertices.size());
                layer.VertexEdges.push_back(&edge);
                planes.Add(edge, start, face.Base);
            }
            CellPoint fallback;
            const PointResult point = planes.Solve(m_Settings, fallback, face.Axis, face.Lines.Count == 2);
            layer.Sources.push_back({Position(face.Base, fallback), layer.VertexEdges.size()});
            layer.Vertices.push_back({Position(face.Base, point.Point), ToVector(Unit(planes.Normal))});
        }
    }

    void SurfaceBuilder::AddCenters(Layer& layer)
    {
        for (Crossing& edge : layer.Crossings)
        {
            const auto& r = edge.Ring;
            if (r[0] == Missing && r[2] == Missing && r[4] == Missing && r[6] == Missing)
            {
                edge.IndexCount = 6;
            }
            else
            {
                if (layer.Vertices.size() >= UINT32_MAX)
                {
                    layer.Result = {Error::VertexCountOverflow, edge.Sample};
                    return;
                }
                CellPoint offset(0.0);
                offset[edge.Axis] = edge.Fraction;
                edge.Center = static_cast<uint32_t>(layer.Vertices.size());
                layer.Vertices.push_back({Position(Coordinates(edge.Sample), offset), ToVector(edge.Gradient)});
                VisitFan(edge, [&](int, int)
                {
                    edge.IndexCount += 3;
                });
            }
            layer.IndexCount += edge.IndexCount;
            if (layer.IndexCount > UINT32_MAX)
            {
                layer.Result = {Error::IndexCountOverflow, edge.Sample};
                return;
            }
        }
    }

    bool SurfaceBuilder::OpposesGradients(size_t z, const Crossing& edge, const CellPoint& normal,
                                           Core::Container::Span<const uint32_t> vertices) const
    {
        bool bHasGradient = false;
        const auto agrees = [&](const CellPoint& g)
        {
            bHasGradient |= g[0] != 0.0 || g[1] != 0.0 || g[2] != 0.0;
            return normal[0] * g[0] + normal[1] * g[1] + normal[2] * g[2] > 0.0;
        };
        if (agrees(edge.Gradient))
        {
            return false;
        }
        // 稜線の片側の勾配と合えばよい。頂点の平均法線では判定しない。
        for (uint32_t vertex : vertices)
        {
            const Layer& owner = VertexLayer(z, vertex);
            for (const Crossing* source : owner.SourceEdges(vertex - owner.VertexStart))
            {
                if (source != &edge && agrees(source->Gradient))
                {
                    return false;
                }
            }
        }
        return bHasGradient;
    }

    void SurfaceBuilder::Triangulate(size_t z, Layer& layer, IsoSurfaceMesh& mesh, bool bMark) const
    {
        size_t cursor = layer.IndexStart;
        for (Crossing& edge : layer.Crossings)
        {
            // 割り方を変えても枚数は同じ。動いた頂点に触れない部分の索引と判定はそのまま使う。
            if (!bMark && !edge.bRebuild)
            {
                cursor += edge.IndexCount;
                continue;
            }
            layer.Report.RemainingOpposedTriangleCount -= edge.OpposedCount;
            edge.OpposedCount = 0;
            const int axis = edge.Axis;
            const bool bIncreasing = m_Grid.Values[edge.Sample] < m_Settings.IsoValue;
            const bool bForward = bIncreasing == m_Settings.bFaceIncreasing;
            const auto vertex = [&](int slot)
            {
                // x 辺では v が z、y 辺では u が z。負の側の頂点だけが一つ下の層に属する。
                const bool bBelow = (axis == 0 && slot >= 5) || (axis == 1 && slot >= 3 && slot <= 5);
                return static_cast<uint32_t>(m_Layers[z - bBelow].VertexStart + edge.Ring[slot]);
            };
            const auto emit = [&](uint32_t a, uint32_t b, uint32_t c)
            {
                const Vector3& p = mesh.Positions[a];
                const CellPoint ab = Difference(mesh.Positions[b], p);
                const CellPoint ac = Difference(mesh.Positions[c], p);
                if (!(Project(ab, ac, axis) > 0.0))
                {
                    layer.Result = {Error::InvalidTriangle, edge.Sample};
                    return;
                }
                // 表裏の指定によらず、値が増える側で勾配と比べる。扇の中心は交点そのものなので動かさない。
                const CellPoint& u = bIncreasing ? ab : ac;
                const CellPoint& v = bIncreasing ? ac : ab;
                const CellPoint normal{Project(u, v, 0), Project(u, v, 1), Project(u, v, 2)};
                const uint32_t corners[] = {a, b, c};
                const size_t first = edge.Center == Missing ? 0 : 1;
                const Core::Container::Span<const uint32_t> vertices(corners + first, 3 - first);
                if (OpposesGradients(z, edge, normal, vertices))
                {
                    ++edge.OpposedCount;
                    if (bMark)
                    {
                        layer.Revert.insert(layer.Revert.end(), vertices.begin(), vertices.end());
                    }
                }
                mesh.Indices[cursor++] = a;
                mesh.Indices[cursor++] = bForward ? b : c;
                mesh.Indices[cursor++] = bForward ? c : b;
            };
            if (edge.Center != Missing)
            {
                VisitFan(edge, [&](int a, int b)
                {
                    emit(static_cast<uint32_t>(layer.VertexStart + edge.Center), vertex(a), vertex(b));
                });
            }
            else
            {
                CellPoint offset(0.0);
                offset[axis] = edge.Fraction;
                const Vector3 center = Position(Coordinates(edge.Sample), offset);
                const uint32_t q[] = {vertex(1), vertex(3), vertex(5), vertex(7)};
                CellPoint p[4];
                for (int j = 0; j < 4; ++j)
                {
                    p[j] = Difference(mesh.Positions[q[j]], center);
                }
                const Diagonal first = Measure(p[0], p[1], p[2], p[3], axis);
                const Diagonal second = Measure(p[1], p[2], p[3], p[0], axis);
                const int i = PreferSecond(first, second) ? 1 : 0;
                emit(q[i], q[i + 1], q[i + 2]);
                emit(q[i + 2], q[(i + 3) % 4], q[i]);
            }
            layer.Report.RemainingOpposedTriangleCount += edge.OpposedCount;
            if (layer.Result.Error != Error::None)
            {
                return;
            }
        }
    }

    // Vector3 の整列用の余白に、作業領域の内容を持ち込まない。
    void StoreVector(Vector3& output, const Vector3& value)
    {
        std::memset(static_cast<void*>(&output), 0, sizeof(output));
        output.x = value.x;
        output.y = value.y;
        output.z = value.z;
    }

    // 勾配の和が消えた頂点だけに、三角形の面積を重みにした法線を索引順に足す。
    void FillMissingNormals(IsoSurfaceMesh& mesh)
    {
        const Vector3 zero;
        if (std::find(mesh.Normals.begin(), mesh.Normals.end(), zero) == mesh.Normals.end())
        {
            return;
        }
        VariableArray<CellPoint> sums(mesh.Normals.size(), CellPoint(0.0));
        for (size_t i = 0; i < mesh.Indices.size(); i += 3)
        {
            const uint32_t* t = mesh.Indices.data() + i;
            const Vector3& a = mesh.Positions[t[0]];
            const CellPoint ab = Difference(mesh.Positions[t[1]], a);
            const CellPoint ac = Difference(mesh.Positions[t[2]], a);
            for (int j = 0; j < 3; ++j)
            {
                if (mesh.Normals[t[j]] == zero)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        sums[t[j]][k] += Project(ab, ac, k);
                    }
                }
            }
        }
        for (size_t i = 0; i < sums.size(); ++i)
        {
            if (mesh.Normals[i] == zero)
            {
                const Vector3 normal = ToVector(Unit(sums[i]));
                StoreVector(mesh.Normals[i], normal == zero ? Vector3(0, 1, 0) : normal);
            }
        }
    }

    IsoSurfaceResult SurfaceBuilder::Build(IsoSurfaceMesh& mesh)
    {
        auto result = ForLayers([&](size_t z, Layer& layer)
        {
            FindCrossings(z, layer);
        });
        if (result.Error != Error::None)
        {
            return result;
        }
        result = ForLayers([&](size_t z, Layer& layer)
        {
            BuildCells(z, layer);
        });
        if (result.Error != Error::None)
        {
            return result;
        }
        result = ForLayers([&](size_t, Layer& layer)
        {
            for (const Face& face : layer.Faces)
            {
                AddFace(face, layer);
                if (layer.Result.Error != Error::None)
                {
                    return;
                }
            }
            layer.Faces = VariableArray<Face>();
        });
        if (result.Error != Error::None)
        {
            return result;
        }
        m_Edges = VariableArray<SampleEdges>();
        result = ForLayers([&](size_t, Layer& layer)
        {
            AddCenters(layer);
        });
        if (result.Error != Error::None)
        {
            return result;
        }

        size_t vertices = 0;
        size_t indices = 0;
        for (Layer& layer : m_Layers)
        {
            layer.VertexStart = vertices;
            layer.IndexStart = indices;
            vertices += layer.Vertices.size();
            indices += layer.IndexCount;
            if (vertices > UINT32_MAX)
            {
                return {Error::VertexCountOverflow};
            }
            if (indices > UINT32_MAX)
            {
                return {Error::IndexCountOverflow};
            }
            mesh.Report.ActiveCellCount += layer.Report.ActiveCellCount;
            mesh.Report.MultiLoopCellCount += layer.Report.MultiLoopCellCount;
            mesh.Report.ClampedCellCount += layer.Report.ClampedCellCount;
            mesh.Report.NoGradientCellCount += layer.Report.NoGradientCellCount;
            mesh.Report.SplitFaceCount += layer.Report.SplitFaceCount;
        }

        mesh.Positions.reserve(vertices);
        mesh.Normals.reserve(vertices);
        mesh.Indices.resize(indices);
        for (Layer& layer : m_Layers)
        {
            for (const Vertex& vertex : layer.Vertices)
            {
                StoreVector(mesh.Positions.emplace_back(), vertex.Position);
                StoreVector(mesh.Normals.emplace_back(), m_Settings.bFaceIncreasing ? vertex.Normal : vertex.Normal * -1.0f);
            }
            layer.Vertices = VariableArray<Vertex>();
        }
        result = ForLayers([&](size_t z, Layer& layer)
        {
            Triangulate(z, layer, mesh, true);
        });
        if (result.Error != Error::None)
        {
            return result;
        }

        // 帯ごとに付けた印を層の順にまとめる。同じ頂点の位置は一度しか変わらない。
        for (size_t z = 0; z < m_Layers.size(); ++z)
        {
            for (uint32_t vertex : m_Layers[z].Revert)
            {
                const Layer& owner = VertexLayer(z, vertex);
                const Vector3& mean = owner.Sources[vertex - owner.VertexStart].Mean;
                if (mesh.Positions[vertex] != mean)
                {
                    StoreVector(mesh.Positions[vertex], mean);
                    ++mesh.Report.RevertedVertexCount;
                    for (Crossing* edge : owner.SourceEdges(vertex - owner.VertexStart))
                    {
                        edge->bRebuild = true;
                    }
                }
            }
        }
        if (mesh.Report.RevertedVertexCount != 0)
        {
            result = ForLayers([&](size_t z, Layer& layer)
            {
                Triangulate(z, layer, mesh, false);
            });
        }
        for (const Layer& layer : m_Layers)
        {
            mesh.Report.RemainingOpposedTriangleCount += layer.Report.RemainingOpposedTriangleCount;
        }
        return result;
    }
} // namespace

    IsoSurfaceResult BuildIsoSurface(const IsoSurfaceGrid& grid, const IsoSurfaceField& field,
                                     IsoSurfaceMesh& outMesh, const IsoSurfaceSettings& settings)
    {
        outMesh = {};
        auto result = Validate(grid, field, settings);
        if (result.Error != Error::None)
        {
            return result;
        }
        IsoSurfaceMesh mesh;
        result = SurfaceBuilder(grid, field, settings).Build(mesh);
        if (result.Error != Error::None)
        {
            return result;
        }
        FillMissingNormals(mesh);
        if (!ExtractBoundaryLoops(mesh.Indices, mesh.Positions.size(), mesh.Boundary))
        {
            return {Error::InvalidBoundary};
        }
        outMesh = std::move(mesh);
        return {};
    }

    const char* DescribeIsoSurfaceError(EIsoSurfaceError error)
    {
        switch (error)
        {
        case Error::None:
            return "成功しました。";
        case Error::InvalidDimensions:
            return "各軸に標本が 2 個以上必要です。";
        case Error::SampleCountOverflow:
            return "標本数の積が上限を超えます。";
        case Error::SampleCountMismatch:
            return "値の数が格子の標本数と一致しません。";
        case Error::NonFiniteSample:
            return "標本に有限でない値があります。";
        case Error::NonFiniteOrigin:
            return "原点の座標が有限ではありません。";
        case Error::InvalidCellSize:
            return "升目の幅は正の有限値にしてください。";
        case Error::NonFiniteIsoValue:
            return "等値が有限ではありません。";
        case Error::InvalidInset:
            return "余白の割合は 0 より大きく 0.25 以下にしてください。";
        case Error::InvalidFeatureThreshold:
            return "角の判定の閾値は 0 以上 1 以下にしてください。";
        case Error::InvalidRefinementSteps:
            return "交点を寄せる回数は 0 以上にしてください。";
        case Error::InvalidLayersPerBand:
            return "帯の層数は 1 以上にしてください。";
        case Error::MissingGradient:
            return "勾配の関数が必要です。";
        case Error::InsufficientPrecision:
            return "座標の精度が足りず、升目の余白を保てません。";
        case Error::VertexCountOverflow:
            return "頂点数が 32 ビットの上限を超えます。";
        case Error::IndexCountOverflow:
            return "索引数が 32 ビットの上限を超えます。";
        case Error::InvalidTriangle:
            return "辺に沿って投影した三角形の面積が正になりません。";
        case Error::InvalidBoundary:
            return "メッシュの縁を輪に分けられません。";
        }
        return "等値面の作成に失敗しました。";
    }
} // namespace NorvesLib::Math
