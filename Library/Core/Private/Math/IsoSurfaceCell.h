#pragma once

// 升目の座標は各軸 0～1。値が等値より小さい角だけを中とする。
// 角は bit0 が x、bit1 が y、bit2 が z。軸番号は x、y、z の順に 0、1、2。
// 辺は軸 × 4 ＋ 残りの 2 軸の位置。番号が小さい軸を bit0 に置く。
// 面は軸 × 2 ＋ 側。どちら側から見ても残りの軸を番号順に u、v とする。
// 面内の角は u ＋ 2v、辺は u 方向が v、v 方向が 2 ＋ u。

#include "Container/FixedArray.h"
#include "Container/Span.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Math::IsoSurfaceDetail
{
    inline constexpr int InvalidLoop = -1;

    struct FaceSegment
    {
        int EdgeA = 0;
        int EdgeB = 0;
    };

    struct FaceSegments
    {
        int Count = 0;
        Core::Container::FixedArray<FaceSegment, 2> Segments;
    };

    struct CellLoops
    {
        int Count = 0;
        Core::Container::FixedArray<int, 12> EdgeLoop = Core::Container::FixedArray<int, 12>(InvalidLoop);
        Core::Container::FixedArray<FaceSegments, 6> Faces;
    };

    // 面内の角番号に、面の側を示すビットを挿入する。
    constexpr int FaceCornerToCellCorner(int face, int corner) noexcept
    {
        const int axis = face / 2;
        const int lower = (1 << axis) - 1;
        return (corner & lower) | ((face & 1) << axis) | ((corner & ~lower) << 1);
    }

    constexpr int FaceEdgeToCellEdge(int face, int edge) noexcept
    {
        const int axis = face / 2;
        const int u = axis == 0 ? 1 : 0;
        const int v = axis == 2 ? 1 : 2;
        const int direction = edge < 2 ? u : v;
        const int other = edge < 2 ? v : u;
        const int side = face & 1;
        const int position = edge & 1;
        return direction * 4 + (axis < other ? side + 2 * position : position + 2 * side);
    }

    namespace CellImpl
    {
        // 対角の積の差の符号を求める。積が両方ともあふれるか、丸めで一致したら指数を分ける。
        inline int CompareProducts(double a, double b, double c, double d) noexcept
        {
            const double left = a * b;
            const double right = c * d;
            if (left != right)
            {
                return left > right ? 1 : -1;
            }
            if (a == 0.0 || b == 0.0 || c == 0.0 || d == 0.0)
            {
                return (a != 0.0 && b != 0.0) - (c != 0.0 && d != 0.0);
            }

            if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || !std::isfinite(d))
            {
                return 0;
            }
            int ea, eb, ec, ed;
            a = std::frexp(a, &ea);
            b = std::frexp(b, &eb);
            c = std::frexp(c, &ec);
            d = std::frexp(d, &ed);
            const int shift = ea + eb - ec - ed;
            if (std::abs(shift) > 1)
            {
                return shift > 0 ? 1 : -1;
            }
            a = std::ldexp(a, shift);
            const double product = c * d;
            const double diff = std::fma(a, b, -product) - std::fma(c, d, -product);
            return (diff > 0.0) - (diff < 0.0);
        }

        // 交差する辺には、その辺を含む 2 面から線分が 1 本ずつ来る。
        struct Neighbors
        {
            int First = -1;
            int Second = -1;

            void Add(int edge) noexcept
            {
                if (First < 0)
                {
                    First = edge;
                }
                else
                {
                    Second = edge;
                }
            }
        };
    } // namespace CellImpl

    // 面内の辺番号を返す。線分は u 方向の辺の番号順に並ぶ。
    inline FaceSegments BuildFaceSegments(const Core::Container::FixedArray<double, 4>& values,
                                          double isoValue = 0.0) noexcept
    {
        FaceSegments result;
        int crossing[4];
        int count = 0;
        for (int edge = 0; edge < 4; ++edge)
        {
            const int direction = edge / 2;
            const int start = (edge & 1) << (1 - direction);
            const int end = start | (1 << direction);
            if ((values[start] < isoValue) != (values[end] < isoValue))
            {
                crossing[count++] = edge;
            }
        }
        if (count == 2)
        {
            result.Count = 1;
            result.Segments[0] = {crossing[0], crossing[1]};
        }
        else if (count == 4)
        {
            // 積が小さい対角の両端を分ける。鞍点が等値なら中の角を分ける。
            // 等値を引くときにあふれないよう、大きな値は同じ倍率で縮める。
            const double scale = std::abs(isoValue) > 1.0 ? 0.5 : 1.0;
            const double level = isoValue * scale;
            const int sign = CellImpl::CompareProducts(values[0] * scale - level, values[3] * scale - level,
                                                       values[1] * scale - level, values[2] * scale - level);
            const bool bSplitFirst = sign < 0 || (sign == 0 && values[0] < isoValue);
            result.Count = 2;
            result.Segments[0] = {0, bSplitFirst ? 2 : 3};
            result.Segments[1] = {1, bSplitFirst ? 3 : 2};
        }
        return result;
    }

    // 交差しない辺の EdgeLoop は InvalidLoop。Faces には面内の辺番号を残す。
    inline CellLoops BuildCellLoops(const Core::Container::FixedArray<double, 8>& values,
                                    double isoValue = 0.0) noexcept
    {
        CellLoops result;
        CellImpl::Neighbors links[12];
        for (int face = 0; face < 6; ++face)
        {
            Core::Container::FixedArray<double, 4> corners;
            for (int i = 0; i < 4; ++i)
            {
                corners[i] = values[FaceCornerToCellCorner(face, i)];
            }
            FaceSegments& lines = result.Faces[face];
            lines = BuildFaceSegments(corners, isoValue);
            for (int i = 0; i < lines.Count; ++i)
            {
                const int a = FaceEdgeToCellEdge(face, lines.Segments[i].EdgeA);
                const int b = FaceEdgeToCellEdge(face, lines.Segments[i].EdgeB);
                links[a].Add(b);
                links[b].Add(a);
            }
        }

        // 未訪問の最小の辺から出発し、来た辺と反対の側へ進む。
        for (int first = 0; first < 12; ++first)
        {
            if (links[first].First < 0 || result.EdgeLoop[first] != InvalidLoop)
            {
                continue;
            }
            int previous = -1;
            int edge = first;
            do
            {
                result.EdgeLoop[edge] = result.Count;
                const CellImpl::Neighbors& pair = links[edge];
                const int next = pair.First == previous ? pair.Second : pair.First;
                previous = edge;
                edge = next;
            } while (edge != first);
            ++result.Count;
        }
        return result;
    }

    using CellPoint = Core::Container::FixedArray<double, 3>;

    struct CellPlane
    {
        CellPoint Position{0.0, 0.0, 0.0};
        CellPoint Normal{0.0, 0.0, 0.0};
    };

    struct PointResult
    {
        CellPoint Point{0.0, 0.0, 0.0};
        bool bClamped = false;
        bool bNoPlanes = false;
        int Rank = 0; // 箱をはみ出した軸を固定する前の、効いた向きの数。
    };

    namespace CellImpl
    {
        struct Matrix3
        {
            double M[3][3]{};
        };

        // 交点の平均からの移動量を未知数とする正規方程式。
        struct NormalSystem
        {
            Matrix3 Matrix;
            double Right[3]{};
            bool bHasPlanes = false;

            void Add(const CellPlane& plane, const CellPoint& mean) noexcept
            {
                const CellPoint& n = plane.Normal;
                double scale = 0.0;
                for (int i = 0; i < 3; ++i)
                {
                    if (!std::isfinite(n[i]) || !std::isfinite(plane.Position[i]))
                    {
                        return;
                    }
                    scale = std::max(scale, std::abs(n[i]));
                }
                if (scale == 0.0)
                {
                    return;
                }

                // 最大成分で割ってから長さを求め、極端な大きさの法線も正規化する。
                double unit[3];
                double lengthSquared = 0.0;
                for (int i = 0; i < 3; ++i)
                {
                    unit[i] = n[i] / scale;
                    lengthSquared += unit[i] * unit[i];
                }
                const double length = std::sqrt(lengthSquared);
                double distance = 0.0;
                for (int i = 0; i < 3; ++i)
                {
                    unit[i] /= length;
                    distance += unit[i] * (plane.Position[i] - mean[i]);
                }
                if (!std::isfinite(distance))
                {
                    return;
                }
                bHasPlanes = true;
                for (int i = 0; i < 3; ++i)
                {
                    Right[i] += unit[i] * distance;
                    for (int j = 0; j < 3; ++j)
                    {
                        Matrix.M[i][j] += unit[i] * unit[j];
                    }
                }
            }

            // 固定する成分を右辺へ移し、対応する行と列を除く。
            void FixAxis(int axis, double offset) noexcept
            {
                for (int i = 0; i < 3; ++i)
                {
                    Right[i] -= Matrix.M[i][axis] * offset;
                    Matrix.M[i][axis] = 0.0;
                    Matrix.M[axis][i] = 0.0;
                }
                Right[axis] = 0.0;
            }
        };

        // ヤコビ法で非対角成分を 1 組消し、同じ回転を固有ベクトルの列に適用する。
        inline void Rotate(Matrix3& matrix, Matrix3& vectors, int p, int q) noexcept
        {
            auto& a = matrix.M;
            const double off = a[p][q];
            if (off == 0.0)
            {
                return;
            }
            const double delta = (a[q][q] - a[p][p]) * 0.5;
            const double tangent = off / (delta + std::copysign(std::hypot(delta, off), delta));
            const double cosine = 1.0 / std::sqrt(1.0 + tangent * tangent);
            const double sine = cosine * tangent;
            a[p][p] -= tangent * off;
            a[q][q] += tangent * off;
            a[p][q] = a[q][p] = 0.0;
            for (int i = 0; i < 3; ++i)
            {
                if (i != p && i != q)
                {
                    const double x = a[i][p];
                    const double y = a[i][q];
                    a[i][p] = a[p][i] = cosine * x - sine * y;
                    a[i][q] = a[q][i] = sine * x + cosine * y;
                }
                const double x = vectors.M[i][p];
                const double y = vectors.M[i][q];
                vectors.M[i][p] = cosine * x - sine * y;
                vectors.M[i][q] = sine * x + cosine * y;
            }
        }

        inline int Solve(const NormalSystem& system, double threshold, CellPoint& point) noexcept
        {
            Matrix3 matrix = system.Matrix;
            Matrix3 vectors;
            auto& a = matrix.M;
            for (int i = 0; i < 3; ++i)
            {
                vectors.M[i][i] = 1.0;
            }
            const double tolerance = (a[0][0] + a[1][1] + a[2][2]) * std::numeric_limits<double>::epsilon();
            for (int sweep = 0; sweep < 10; ++sweep)
            {
                if (std::max({std::abs(a[0][1]), std::abs(a[0][2]), std::abs(a[1][2])}) <= tolerance)
                {
                    break;
                }
                Rotate(matrix, vectors, 0, 1);
                Rotate(matrix, vectors, 0, 2);
                Rotate(matrix, vectors, 1, 2);
            }

            // 正規方程式の係数行列の固有値は、法線を並べた行列の特異値の 2 乗。
            const double cutoff = std::max({a[0][0], a[1][1], a[2][2]}) * threshold * threshold;
            int rank = 0;
            for (int i = 0; i < 3; ++i)
            {
                if (a[i][i] <= tolerance || a[i][i] < cutoff)
                {
                    continue;
                }
                ++rank;
                double projection = 0.0;
                for (int j = 0; j < 3; ++j)
                {
                    projection += vectors.M[j][i] * system.Right[j];
                }
                const double step = projection / a[i][i];
                for (int j = 0; j < 3; ++j)
                {
                    point[j] += vectors.M[j][i] * step;
                }
            }
            return rank;
        }

        inline void PrepareBounds(CellPoint& boxMin, CellPoint& boxMax, CellPoint& mean) noexcept
        {
            for (int i = 0; i < 3; ++i)
            {
                if (!std::isfinite(boxMin[i]))
                {
                    boxMin[i] = 0.0;
                }
                if (!std::isfinite(boxMax[i]))
                {
                    boxMax[i] = 1.0;
                }
                if (boxMin[i] > boxMax[i])
                {
                    std::swap(boxMin[i], boxMax[i]);
                }
                if (!std::isfinite(mean[i]))
                {
                    mean[i] = boxMin[i] * 0.5 + boxMax[i] * 0.5;
                }
            }
        }

        // はみ出しが同じなら、先に調べた番号の小さい軸を残す。
        inline int FindOutsideAxis(CellPoint& point, const CellPoint& mean, const CellPoint& boxMin,
                                   const CellPoint& boxMax, const bool (&bFixed)[3]) noexcept
        {
            int worst = -1;
            double excess = 0.0;
            for (int i = 0; i < 3; ++i)
            {
                double& value = point[i];
                if (bFixed[i] || !std::isfinite(value))
                {
                    value = mean[i];
                }
                const double distance = std::max(boxMin[i] - value, value - boxMax[i]);
                if (distance > excess)
                {
                    worst = i;
                    excess = distance;
                }
            }
            return worst;
        }
    } // namespace CellImpl

    // mean は法線が使えない交点も含む平均。fixedAxis は -1 で指定なし、0～2 でその軸を平均に固定する。
    // 固定値が箱の外なら箱の端を使う。threshold は最大特異値に対する比の下限。
    inline PointResult SolveCellPoint(Core::Container::Span<const CellPlane> planes, CellPoint mean,
                                      CellPoint boxMin, CellPoint boxMax, int fixedAxis = -1,
                                      double threshold = 0.1) noexcept
    {
        PointResult result;
        CellImpl::PrepareBounds(boxMin, boxMax, mean);
        if (!std::isfinite(threshold) || threshold < 0.0)
        {
            threshold = 0.1;
        }

        CellImpl::NormalSystem system;
        for (const CellPlane& plane : planes)
        {
            system.Add(plane, mean);
        }
        result.bNoPlanes = !system.bHasPlanes;
        if (result.bNoPlanes)
        {
            for (int i = 0; i < 3; ++i)
            {
                result.Point[i] = std::clamp(mean[i], boxMin[i], boxMax[i]);
                result.bClamped = result.bClamped || result.Point[i] != mean[i];
            }
            return result;
        }

        bool bFixed[3]{};
        if (fixedAxis >= 0 && fixedAxis < 3)
        {
            const double bound = std::clamp(mean[fixedAxis], boxMin[fixedAxis], boxMax[fixedAxis]);
            result.bClamped = bound != mean[fixedAxis];
            system.FixAxis(fixedAxis, bound - mean[fixedAxis]);
            mean[fixedAxis] = bound;
            bFixed[fixedAxis] = true;
        }

        // 1 回ごとに少なくとも 1 軸が確定する。残りの軸は元の平均から解き直す。
        for (int pass = 0; pass < 3; ++pass)
        {
            result.Point = mean;
            const int rank = CellImpl::Solve(system, threshold, result.Point);
            if (pass == 0)
            {
                result.Rank = rank;
            }

            const int worst = CellImpl::FindOutsideAxis(result.Point, mean, boxMin, boxMax, bFixed);
            if (worst < 0)
            {
                return result;
            }
            result.bClamped = true;
            const double bound = std::clamp(result.Point[worst], boxMin[worst], boxMax[worst]);
            system.FixAxis(worst, bound - mean[worst]);
            mean[worst] = bound;
            bFixed[worst] = true;
        }
        result.Point = mean;
        return result;
    }
} // namespace NorvesLib::Math::IsoSurfaceDetail
