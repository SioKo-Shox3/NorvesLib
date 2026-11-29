// 頂点と面積標本から、衝突形状を決定的に当てはめる。
#include "CollisionFitter.h"

#include "Math/QuaternionUtils.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Math::Quaternion;
        using Math::Vector3;

        constexpr double Pi = 3.14159265358979323846;
        constexpr double Infinity = std::numeric_limits<double>::infinity();
        constexpr double MinimumRadius = 1e-6;

        struct DoubleVector
        {
            double Values[3]{};

            double& operator[](size_t axis) { return Values[axis]; }
            double operator[](size_t axis) const { return Values[axis]; }

            DoubleVector operator+(const DoubleVector& v) const
            {
                return {{Values[0] + v[0], Values[1] + v[1], Values[2] + v[2]}};
            }

            DoubleVector operator-(const DoubleVector& v) const
            {
                return {{Values[0] - v[0], Values[1] - v[1], Values[2] - v[2]}};
            }

            DoubleVector operator*(double scale) const
            {
                return {{Values[0] * scale, Values[1] * scale, Values[2] * scale}};
            }
        };

        DoubleVector ToDouble(const Vector3& point)
        {
            return {{point.x, point.y, point.z}};
        }

        float ToFloat(double value)
        {
            constexpr double maxFloat = std::numeric_limits<float>::max();
            if (std::abs(value) > maxFloat)
            {
                return std::copysign(std::numeric_limits<float>::infinity(), value < 0.0 ? -1.0f : 1.0f);
            }
            return static_cast<float>(value);
        }

        float RoundUpToFloat(double value)
        {
            const float rounded = ToFloat(value);
            if (rounded < value)
            {
                return std::nextafter(rounded, std::numeric_limits<float>::infinity());
            }
            return rounded;
        }

        Vector3 ToVector3(const DoubleVector& point)
        {
            return {ToFloat(point[0]), ToFloat(point[1]), ToFloat(point[2])};
        }

        bool IsFinite(const Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        double Dot(const DoubleVector& a, const DoubleVector& b)
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        DoubleVector Cross(const DoubleVector& a, const DoubleVector& b)
        {
            return {{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}};
        }

        double LengthSquared(const DoubleVector& v)
        {
            return Dot(v, v);
        }

        struct ProjectionRange
        {
            double Min = Infinity;
            double Max = -Infinity;

            void Include(double value)
            {
                Min = std::min(Min, value);
                Max = std::max(Max, value);
            }

            double Width() const { return Max - Min; }
            double Midpoint() const { return (Min + Max) * 0.5; }
        };

        CollisionFitStatus ValidateInput(const CollisionFitInput& input)
        {
            const size_t vertexCount = input.Positions.size() / 3;
            if (input.Positions.size() % 3 != 0 || input.Indices.size() % 3 != 0 ||
                !std::all_of(input.Positions.begin(), input.Positions.end(), [](float value) { return std::isfinite(value); }) ||
                !std::all_of(input.Indices.begin(), input.Indices.end(), [vertexCount](uint32_t index) { return index < vertexCount; }))
            {
                return CollisionFitStatus::InvalidInput;
            }
            if (input.Positions.empty() || input.Indices.empty())
            {
                return CollisionFitStatus::NoGeometry;
            }
            return CollisionFitStatus::Success;
        }

        bool ValidateOptions(const CollisionFitOptions& options)
        {
            return options.Mode <= CollisionFitMode::Convex &&
                options.Capsule.Axis <= CollisionCapsuleAxis::Pca &&
                !(options.Box.YawOnly && options.Box.Aabb) &&
                options.Capsule.RadiusPercentile > 0.0f && options.Capsule.RadiusPercentile <= 1.0f &&
                options.Compound.MaxParts >= 1 && options.Compound.MaxParts <= MaxCollisionCompoundParts &&
                options.Compound.MinVolumeRatio > 0.0f && options.Compound.MinVolumeRatio <= 1.0f &&
                options.Convex.MaxVertices >= 4 && options.Convex.MaxVertices <= 256 &&
                options.PerBone.MinWeight >= 0.0f && options.PerBone.MinWeight < 1.0f &&
                options.SurfaceSampleCount <= 2000000;
        }

        CollisionFitStatus ValidateSkin(const CollisionFitInput& input)
        {
            if (input.JointIndices.empty() || input.JointWeights.empty() || input.JointNames.empty())
            {
                return CollisionFitStatus::MissingSkin;
            }
            const size_t slotCount = input.JointIndices.size();
            const size_t jointCount = input.JointNames.size();
            if (slotCount % 4 != 0 || slotCount / 4 != input.Positions.size() / 3 ||
                slotCount != input.JointWeights.size() ||
                !std::all_of(input.JointIndices.begin(), input.JointIndices.end(), [jointCount](uint32_t index) { return index < jointCount; }) ||
                !std::all_of(input.JointWeights.begin(), input.JointWeights.end(), [](float weight) { return std::isfinite(weight) && weight >= 0.0f; }))
            {
                return CollisionFitStatus::InvalidInput;
            }
            return CollisionFitStatus::Success;
        }

        uint64_t NextRandom(uint64_t& state)
        {
            // SplitMix64。整数演算のオーバーフローで状態を巡回させる。
            uint64_t value = (state += 0x9E3779B97F4A7C15ull);
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
            return value ^ (value >> 31);
        }

        double Uniform(uint64_t& state)
        {
            return static_cast<double>(NextRandom(state) >> 11) * 0x1.0p-53;
        }

        struct PointSet
        {
            // 頂点を入力順に並べ、その後ろに表面標本を置く。
            VariableArray<Vector3> Points;
            VariableArray<size_t> SampleTriangleOffsets;
        };

        PointSet BuildPointSet(const CollisionFitInput& input, const CollisionFitOptions& options)
        {
            PointSet result;
            result.Points.reserve(input.Positions.size() / 3);
            for (size_t offset = 0; offset < input.Positions.size(); offset += 3)
            {
                result.Points.emplace_back(input.Positions[offset], input.Positions[offset + 1], input.Positions[offset + 2]);
            }
            if (options.SurfaceSampleCount == 0)
            {
                return result;
            }

            struct TriangleArea
            {
                double Cumulative;
                size_t IndexOffset;
            };
            VariableArray<TriangleArea> areas;
            areas.reserve(input.Indices.size() / 3);
            double totalArea = 0.0;
            for (size_t offset = 0; offset < input.Indices.size(); offset += 3)
            {
                const DoubleVector a = ToDouble(result.Points[input.Indices[offset]]);
                const DoubleVector b = ToDouble(result.Points[input.Indices[offset + 1]]);
                const DoubleVector c = ToDouble(result.Points[input.Indices[offset + 2]]);
                const double area = 0.5 * std::sqrt(LengthSquared(Cross(b - a, c - a)));
                if (area > 0.0)
                {
                    totalArea += area;
                    areas.push_back({totalArea, offset});
                }
            }
            if (areas.empty())
            {
                return result;
            }

            result.Points.reserve(result.Points.size() + options.SurfaceSampleCount);
            result.SampleTriangleOffsets.reserve(options.SurfaceSampleCount);
            uint64_t state = options.Seed;
            for (uint32_t sample = 0; sample < options.SurfaceSampleCount; ++sample)
            {
                const double target = std::min(Uniform(state) * totalArea, std::nextafter(totalArea, 0.0));
                const auto triangle = std::upper_bound(areas.begin(), areas.end(), target,
                    [](double value, const TriangleArea& entry) { return value < entry.Cumulative; });
                const size_t offset = triangle->IndexOffset;
                const DoubleVector a = ToDouble(result.Points[input.Indices[offset]]);
                const DoubleVector b = ToDouble(result.Points[input.Indices[offset + 1]]);
                const DoubleVector c = ToDouble(result.Points[input.Indices[offset + 2]]);
                const double root = std::sqrt(Uniform(state));
                const double edge = Uniform(state);
                DoubleVector point;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    // 重心座標は (1 - root, root × (1 - edge), root × edge)。
                    point[axis] = std::lerp(a[axis], std::lerp(b[axis], c[axis], edge), root);
                }
                result.Points.push_back(ToVector3(point));
                result.SampleTriangleOffsets.push_back(offset);
            }
            return result;
        }

        DoubleVector GetCentroid(Span<const Vector3> points)
        {
            const DoubleVector origin = ToDouble(points.front());
            DoubleVector sum;
            for (const Vector3& point : points)
            {
                sum = sum + (ToDouble(point) - origin);
            }
            return origin + sum * (1.0 / static_cast<double>(points.size()));
        }

        struct PrincipalAxes
        {
            DoubleVector Centroid;
            DoubleVector Vectors[3] = {{{1.0, 0.0, 0.0}}, {{0.0, 1.0, 0.0}}, {{0.0, 0.0, 1.0}}};
            double Eigenvalues[3]{};
        };

        PrincipalAxes GetPrincipalAxes(Span<const Vector3> points)
        {
            PrincipalAxes result;
            result.Centroid = GetCentroid(points);
            double covariance[3][3]{};
            for (const Vector3& point : points)
            {
                const DoubleVector delta = ToDouble(point) - result.Centroid;
                for (size_t row = 0; row < 3; ++row)
                {
                    for (size_t column = row; column < 3; ++column)
                    {
                        covariance[row][column] += delta[row] * delta[column];
                    }
                }
            }
            const double count = static_cast<double>(points.size());
            for (size_t row = 0; row < 3; ++row)
            {
                for (size_t column = row; column < 3; ++column)
                {
                    covariance[row][column] /= count;
                    covariance[column][row] = covariance[row][column];
                }
            }

            const double tolerance = std::max({covariance[0][0], covariance[1][1], covariance[2][2]}) * 1e-12;
            // 巡回 Jacobi 法。各巡回で成分 (0,1)、(0,2)、(1,2) をこの順に消す。
            for (int sweep = 0; sweep < 50; ++sweep)
            {
                if (std::max({std::abs(covariance[0][1]), std::abs(covariance[0][2]), std::abs(covariance[1][2])}) <= tolerance)
                {
                    break;
                }
                for (size_t p = 0; p < 2; ++p)
                {
                    for (size_t q = p + 1; q < 3; ++q)
                    {
                        const double offDiagonal = covariance[p][q];
                        if (std::abs(offDiagonal) <= tolerance)
                        {
                            continue;
                        }
                        const double tau = (covariance[q][q] - covariance[p][p]) / (2.0 * offDiagonal);
                        const double t = std::copysign(1.0, tau) / (std::abs(tau) + std::sqrt(1.0 + tau * tau));
                        const double c = 1.0 / std::sqrt(1.0 + t * t);
                        const double s = t * c;
                        const size_t r = 3 - p - q;
                        const double rp = covariance[r][p];
                        const double rq = covariance[r][q];
                        covariance[p][p] -= t * offDiagonal;
                        covariance[q][q] += t * offDiagonal;
                        covariance[p][q] = covariance[q][p] = 0.0;
                        covariance[r][p] = covariance[p][r] = c * rp - s * rq;
                        covariance[r][q] = covariance[q][r] = s * rp + c * rq;

                        const DoubleVector oldP = result.Vectors[p];
                        const DoubleVector oldQ = result.Vectors[q];
                        result.Vectors[p] = oldP * c - oldQ * s;
                        result.Vectors[q] = oldP * s + oldQ * c;
                    }
                }
            }
            for (size_t axis = 0; axis < 3; ++axis)
            {
                result.Eigenvalues[axis] = covariance[axis][axis];
            }
            return result;
        }

        DoubleVector RotatedAxis(const Quaternion& rotation, const Vector3& localAxis)
        {
            const DoubleVector axis = ToDouble(rotation * localAxis);
            return axis * (1.0 / std::sqrt(LengthSquared(axis)));
        }

        Quaternion UnitQuaternion(double x, double y, double z, double w)
        {
            const double scale = 1.0 / std::sqrt(x * x + y * y + z * z + w * w);
            return {static_cast<float>(x * scale), static_cast<float>(y * scale),
                    static_cast<float>(z * scale), static_cast<float>(w * scale)};
        }

        Quaternion RotationFromAxes(const DoubleVector (&axes)[3])
        {
            // 軸を列に置く。Quaternion::operator* の q v q⁻¹ で局所の単位軸が対応する列へ回る。
            const double trace = axes[0][0] + axes[1][1] + axes[2][2];
            if (trace > 0.0)
            {
                const double scale = 2.0 * std::sqrt(1.0 + trace);
                return UnitQuaternion((axes[1][2] - axes[2][1]) / scale,
                                      (axes[2][0] - axes[0][2]) / scale,
                                      (axes[0][1] - axes[1][0]) / scale, scale * 0.25);
            }

            size_t i = 0;
            for (size_t axis = 1; axis < 3; ++axis)
            {
                if (axes[axis][axis] > axes[i][i])
                {
                    i = axis;
                }
            }
            const size_t j = (i + 1) % 3;
            const size_t k = (i + 2) % 3;
            const double scale = 2.0 * std::sqrt(1.0 + axes[i][i] - axes[j][j] - axes[k][k]);
            DoubleVector imaginary;
            imaginary[i] = scale * 0.25;
            imaginary[j] = (axes[i][j] + axes[j][i]) / scale;
            imaginary[k] = (axes[i][k] + axes[k][i]) / scale;
            return UnitQuaternion(imaginary[0], imaginary[1], imaginary[2], (axes[j][k] - axes[k][j]) / scale);
        }

        Quaternion GetAlignedBoxRotation(const DoubleVector (&candidates)[3])
        {
            DoubleVector axes[3];
            bool assignedAxes[3]{};
            bool assignedVectors[3]{};
            for (size_t assigned = 0; assigned < 3; ++assigned)
            {
                double bestAlignment = -1.0;
                size_t bestAxis = 0;
                size_t bestVector = 0;
                // 同じ内積なら、入力軸の番号、次に固有ベクトルの番号が小さい組を優先する。
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    if (assignedAxes[axis])
                    {
                        continue;
                    }
                    for (size_t vector = 0; vector < 3; ++vector)
                    {
                        const double alignment = std::abs(candidates[vector][axis]);
                        if (!assignedVectors[vector] && alignment > bestAlignment)
                        {
                            bestAlignment = alignment;
                            bestAxis = axis;
                            bestVector = vector;
                        }
                    }
                }
                assignedAxes[bestAxis] = true;
                assignedVectors[bestVector] = true;
                axes[bestAxis] = candidates[bestVector];
                if (axes[bestAxis][bestAxis] < 0.0)
                {
                    axes[bestAxis] = axes[bestAxis] * -1.0;
                }
            }
            if (Dot(Cross(axes[0], axes[1]), axes[2]) < 0.0)
            {
                axes[2] = axes[2] * -1.0;
            }
            return RotationFromAxes(axes);
        }

        double GetShapeVolume(const CollisionFitShape& shape)
        {
            const double x = shape.Dimensions.x;
            const double y = shape.Dimensions.y;
            const double z = shape.Dimensions.z;
            const double sphereVolume = (4.0 / 3.0) * Pi * x * x * x;
            switch (shape.Kind)
            {
            case CollisionFitShapeKind::Sphere: return sphereVolume;
            case CollisionFitShapeKind::Box: return 8.0 * x * y * z;
            case CollisionFitShapeKind::Capsule: return sphereVolume + Pi * x * x * (2.0 * y);
            case CollisionFitShapeKind::Convex: return 0.0;
            }
            return 0.0;
        }

        ProjectionRange Project(Span<const Vector3> points, const DoubleVector& origin, const DoubleVector& axis)
        {
            ProjectionRange range;
            for (const Vector3& point : points)
            {
                range.Include(Dot(ToDouble(point) - origin, axis));
            }
            return range;
        }

        void RefinePcaBoxAxes(Span<const Vector3> points, const double (&eigenvalues)[3], DoubleVector (&axes)[3])
        {
            constexpr double relativeTolerance = 0.05;
            const auto extrema = std::minmax_element(eigenvalues, eigenvalues + 3);
            if (*extrema.second - *extrema.first <= *extrema.second * relativeTolerance)
            {
                // 3 本とも近い場合は、回転の基準にする固有軸が定まらない。
                return;
            }

            size_t first = 0;
            size_t second = 0;
            double bestGap = Infinity;
            for (size_t p = 0; p < 2; ++p)
            {
                for (size_t q = p + 1; q < 3; ++q)
                {
                    const double larger = std::max(eigenvalues[p], eigenvalues[q]);
                    const double gap = std::abs(eigenvalues[p] - eigenvalues[q]);
                    if (gap <= larger * relativeTolerance)
                    {
                        const double relativeGap = larger > 0.0 ? gap / larger : 0.0;
                        // 複数の組が近い場合は、相対差、次に固有軸の番号が小さい組を使う。
                        if (relativeGap < bestGap)
                        {
                            bestGap = relativeGap;
                            first = p;
                            second = q;
                        }
                    }
                }
            }
            if (first == second)
            {
                return;
            }

            const DoubleVector u = axes[first];
            const DoubleVector v = axes[second];
            const DoubleVector& fixedAxis = axes[3 - first - second];
            const double sign = Dot(Cross(u, v), fixedAxis) < 0.0 ? -1.0 : 1.0;
            const DoubleVector origin = ToDouble(points.front());
            double bestArea = Infinity;
            // 残りの固有軸を固定し、直交する断面内を 1 度刻みで回す。
            for (int degrees = 0; degrees < 90; ++degrees)
            {
                const double angle = degrees * (Pi / 180.0);
                const double c = std::cos(angle);
                const double s = std::sin(angle) * sign;
                const DoubleVector rotatedU = u * c + v * s;
                const DoubleVector rotatedV = v * c - u * s;
                const double area = Project(points, origin, rotatedU).Width() * Project(points, origin, rotatedV).Width();
                if (area < bestArea)
                {
                    bestArea = area;
                    axes[first] = rotatedU;
                    axes[second] = rotatedV;
                }
            }
        }

        CollisionFitShape FitOrientedBox(Span<const Vector3> points, const Quaternion& rotation)
        {
            CollisionFitShape shape;
            shape.Rotation = rotation;
            const DoubleVector axes[] = {RotatedAxis(rotation, Vector3::UnitX), RotatedAxis(rotation, Vector3::UnitY),
                                         RotatedAxis(rotation, Vector3::UnitZ)};
            const DoubleVector origin = ToDouble(points.front());
            ProjectionRange ranges[3];
            DoubleVector center = origin;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                ranges[axis] = Project(points, origin, axes[axis]);
                center = center + axes[axis] * ranges[axis].Midpoint();
            }
            shape.Center = ToVector3(center);
            if (!IsFinite(shape.Center))
            {
                return shape;
            }

            // 中心を float で保存した後も点が箱の内側に入るように半寸法を求める。
            const DoubleVector centerOffset = ToDouble(shape.Center) - origin;
            DoubleVector half;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const double midpoint = Dot(centerOffset, axes[axis]);
                half[axis] = std::max(ranges[axis].Max - midpoint, midpoint - ranges[axis].Min);
            }
            const double minimum = std::max(1e-6, std::max({half[0], half[1], half[2]}) * 1e-4);
            shape.Dimensions = {RoundUpToFloat(std::max(half[0], minimum)), RoundUpToFloat(std::max(half[1], minimum)),
                                RoundUpToFloat(std::max(half[2], minimum))};
            return shape;
        }

        Quaternion GetYawBoxRotation(Span<const Vector3> points)
        {
            const DoubleVector origin = ToDouble(points.front());
            double bestArea = Infinity;
            Quaternion bestRotation;
            for (int degrees = 0; degrees <= 90; ++degrees)
            {
                const Quaternion rotation = Math::QuaternionUtils::FromAxisAngle(Vector3::UnitY, static_cast<float>(degrees * (Pi / 180.0)));
                const ProjectionRange x = Project(points, origin, RotatedAxis(rotation, Vector3::UnitX));
                const ProjectionRange z = Project(points, origin, RotatedAxis(rotation, Vector3::UnitZ));
                const double area = x.Width() * z.Width();
                if (area < bestArea)
                {
                    bestArea = area;
                    bestRotation = rotation;
                }
            }
            return bestRotation;
        }

        CollisionFitShape FitBox(Span<const Vector3> points, const CollisionBoxOptions& options)
        {
            if (options.Aabb)
            {
                return FitOrientedBox(points, Quaternion::Identity);
            }
            if (options.YawOnly)
            {
                return FitOrientedBox(points, GetYawBoxRotation(points));
            }

            const PrincipalAxes principal = GetPrincipalAxes(points);
            DoubleVector axes[] = {principal.Vectors[0], principal.Vectors[1], principal.Vectors[2]};
            RefinePcaBoxAxes(points, principal.Eigenvalues, axes);
            CollisionFitShape obb = FitOrientedBox(points, GetAlignedBoxRotation(axes));
            CollisionFitShape aabb = FitOrientedBox(points, Quaternion::Identity);
            if (IsFinite(obb.Center) && IsFinite(obb.Dimensions) && GetShapeVolume(obb) < GetShapeVolume(aabb))
            {
                return obb;
            }
            return aabb;
        }

        CollisionFitShape MakeSphere(const DoubleVector& center, double radius)
        {
            CollisionFitShape shape;
            shape.Kind = CollisionFitShapeKind::Sphere;
            shape.Center = ToVector3(center);
            shape.Dimensions.x = std::max(ToFloat(radius), RoundUpToFloat(MinimumRadius));
            return shape;
        }

        DoubleVector FindFarthest(Span<const Vector3> points, const DoubleVector& from)
        {
            DoubleVector farthest = ToDouble(points.front());
            double maxDistance = 0.0;
            for (const Vector3& point : points)
            {
                const DoubleVector position = ToDouble(point);
                const double distance = LengthSquared(position - from);
                if (distance > maxDistance)
                {
                    maxDistance = distance;
                    farthest = position;
                }
            }
            return farthest;
        }

        struct RitterSphere
        {
            DoubleVector Center;
            double Radius;

            void Include(const Vector3& point)
            {
                const DoubleVector delta = ToDouble(point) - Center;
                const double distance = std::sqrt(LengthSquared(delta));
                if (distance > Radius)
                {
                    const double expanded = (Radius + distance) * 0.5;
                    Center = Center + delta * ((expanded - Radius) / distance);
                    Radius = expanded;
                }
            }
        };

        size_t RandomIndex(uint64_t& state, size_t count)
        {
            const uint64_t bound = static_cast<uint64_t>(count);
            const uint64_t threshold = (uint64_t{0} - bound) % bound;
            uint64_t value;
            do
            {
                value = NextRandom(state);
            } while (value < threshold);
            return static_cast<size_t>(value % bound);
        }

        CollisionFitShape FitSphere(Span<const Vector3> points, uint64_t seed)
        {
            const DoubleVector a = FindFarthest(points, ToDouble(points.front()));
            const DoubleVector b = FindFarthest(points, a);
            RitterSphere best{a + (b - a) * 0.5, std::sqrt(LengthSquared(b - a)) * 0.5};
            for (const Vector3& point : points)
            {
                best.Include(point);
            }

            VariableArray<size_t> order(points.size());
            for (size_t index = 0; index < order.size(); ++index)
            {
                order[index] = index;
            }
            // 最良の球を少し縮め、Fisher–Yates で並べ直した点を順に取り込む。
            for (int iteration = 0; iteration < 8; ++iteration)
            {
                for (size_t count = order.size(); count > 1; --count)
                {
                    std::swap(order[count - 1], order[RandomIndex(seed, count)]);
                }
                RitterSphere candidate{best.Center, best.Radius * 0.95};
                for (size_t index : order)
                {
                    candidate.Include(points[index]);
                }
                if (candidate.Radius < best.Radius)
                {
                    best = candidate;
                }
            }

            CollisionFitShape shape = MakeSphere(best.Center, best.Radius);
            if (IsFinite(shape.Center))
            {
                const DoubleVector center = ToDouble(shape.Center);
                const double enclosingRadius = std::sqrt(LengthSquared(FindFarthest(points, center) - center));
                float radius = RoundUpToFloat(std::max(best.Radius, enclosingRadius));
                if (radius > 0.0f && radius < std::numeric_limits<float>::max())
                {
                    radius = std::nextafter(radius, std::numeric_limits<float>::infinity());
                }
                shape.Dimensions.x = std::max(radius, shape.Dimensions.x);
            }
            return shape;
        }

        Quaternion GetCapsulePcaRotation(const PrincipalAxes& principal)
        {
            const size_t axis = std::max_element(principal.Eigenvalues, principal.Eigenvalues + 3) - principal.Eigenvalues;
            DoubleVector direction = principal.Vectors[axis];
            size_t closest = 0;
            for (size_t component = 1; component < 3; ++component)
            {
                if (std::abs(direction[component]) > std::abs(direction[closest]))
                {
                    closest = component;
                }
            }
            if (direction[closest] < 0.0)
            {
                direction = direction * -1.0;
            }

            // +Y × 軸を回転軸とする。atan2 で角度を求め、+Y に近い軸の微小な傾きも保持する。
            const double crossLength = std::hypot(direction[0], direction[2]);
            if (crossLength == 0.0)
            {
                return Quaternion::Identity;
            }
            const Vector3 rotationAxis(static_cast<float>(direction[2] / crossLength), 0.0f,
                                       static_cast<float>(-direction[0] / crossLength));
            const float angle = static_cast<float>(std::atan2(crossLength, direction[1]));
            return Math::QuaternionUtils::FromAxisAngle(rotationAxis, angle);
        }

        CollisionFitShape FitCapsule(Span<const Vector3> points, const CollisionCapsuleOptions& options)
        {
            Quaternion rotation;
            DoubleVector centroid;
            if (options.Axis == CollisionCapsuleAxis::Pca)
            {
                const PrincipalAxes principal = GetPrincipalAxes(points);
                rotation = GetCapsulePcaRotation(principal);
                centroid = principal.Centroid;
            }
            else
            {
                centroid = GetCentroid(points);
            }

            const DoubleVector axis = RotatedAxis(rotation, Vector3::UnitY);
            ProjectionRange axial;
            VariableArray<double> squaredDistances;
            squaredDistances.reserve(points.size());
            for (const Vector3& point : points)
            {
                const DoubleVector delta = ToDouble(point) - centroid;
                axial.Include(Dot(delta, axis));
                squaredDistances.push_back(LengthSquared(Cross(delta, axis)));
            }

            // 細い枝や尾の影響を抑える百分位で半径を決めるため、全点を包む形状にはならない。
            std::sort(squaredDistances.begin(), squaredDistances.end());
            const double rank = std::ceil(static_cast<double>(options.RadiusPercentile) * static_cast<double>(points.size()));
            const size_t index = static_cast<size_t>(std::clamp(rank, 1.0, static_cast<double>(points.size()))) - 1;
            const double axialHalfLength = axial.Width() * 0.5;
            const double minimumRadius = std::max(MinimumRadius, axialHalfLength * 1e-4);
            const double radius = std::max(std::sqrt(squaredDistances[index]), minimumRadius);
            const double halfHeight = axialHalfLength - radius;
            const DoubleVector center = centroid + axis * axial.Midpoint();
            if (halfHeight < 0.0)
            {
                return MakeSphere(center, std::max(radius, axialHalfLength));
            }
            CollisionFitShape shape;
            shape.Kind = CollisionFitShapeKind::Capsule;
            shape.Center = ToVector3(center);
            shape.Rotation = rotation;
            shape.Dimensions = {std::max(ToFloat(radius), RoundUpToFloat(minimumRadius)), ToFloat(halfHeight), 0.0f};
            return shape;
        }

        struct VertexJoints
        {
            uint32_t Indices[4]{};
            size_t Count = 0;

            bool Contains(uint32_t joint) const
            {
                return std::find(Indices, Indices + Count, joint) != Indices + Count;
            }
        };

        VertexJoints GetVertexJoints(const CollisionFitInput& input, size_t vertex, float minWeight)
        {
            VertexJoints result;
            const uint32_t* indices = input.JointIndices.data() + vertex * 4;
            const float* weights = input.JointWeights.data() + vertex * 4;
            for (size_t slot = 0; slot < 4; ++slot)
            {
                const uint32_t joint = indices[slot];
                if (std::find(indices, indices + slot, joint) != indices + slot)
                {
                    continue;
                }
                double weight = weights[slot];
                for (size_t other = slot + 1; other < 4; ++other)
                {
                    if (indices[other] == joint)
                    {
                        weight += weights[other];
                    }
                }
                if (weight > minWeight)
                {
                    result.Indices[result.Count++] = joint;
                }
            }
            return result;
        }

        VariableArray<CollisionFitShape> FitBoneCapsules(const CollisionFitInput& input, const PointSet& pointSet,
                                                       const CollisionFitOptions& options)
        {
            const size_t vertexCount = input.Positions.size() / 3;
            VariableArray<VertexJoints> memberships(vertexCount);
            VariableArray<VariableArray<Vector3>> jointPoints(input.JointNames.size());
            for (size_t vertex = 0; vertex < vertexCount; ++vertex)
            {
                const VertexJoints joints = GetVertexJoints(input, vertex, options.PerBone.MinWeight);
                memberships[vertex] = joints;
                for (size_t index = 0; index < joints.Count; ++index)
                {
                    jointPoints[joints.Indices[index]].push_back(pointSet.Points[vertex]);
                }
            }
            for (size_t sample = 0; sample < pointSet.SampleTriangleOffsets.size(); ++sample)
            {
                const size_t offset = pointSet.SampleTriangleOffsets[sample];
                const VertexJoints& a = memberships[input.Indices[offset]];
                const VertexJoints& b = memberships[input.Indices[offset + 1]];
                const VertexJoints& c = memberships[input.Indices[offset + 2]];
                for (size_t index = 0; index < a.Count; ++index)
                {
                    const uint32_t joint = a.Indices[index];
                    if (b.Contains(joint) && c.Contains(joint))
                    {
                        jointPoints[joint].push_back(pointSet.Points[vertexCount + sample]);
                    }
                }
            }

            VariableArray<CollisionFitShape> shapes;
            const CollisionCapsuleOptions capsule{CollisionCapsuleAxis::Pca, options.Capsule.RadiusPercentile};
            for (size_t joint = 0; joint < jointPoints.size(); ++joint)
            {
                if (jointPoints[joint].size() >= 4)
                {
                    CollisionFitShape shape = FitCapsule(jointPoints[joint], capsule);
                    shape.JointName = input.JointNames[joint];
                    shapes.push_back(std::move(shape));
                }
            }
            return shapes;
        }

        constexpr int VoxelResolution = 32;

        struct GridCoordinate
        {
            int Values[3]{};
            int& operator[](size_t axis) { return Values[axis]; }
            int operator[](size_t axis) const { return Values[axis]; }
        };

        struct GridLayout
        {
            GridCoordinate Size;

            size_t GetCount() const
            {
                return static_cast<size_t>(Size[0] * Size[1] * Size[2]);
            }

            size_t GetIndex(int x, int y, int z) const
            {
                return static_cast<size_t>(x + Size[0] * (y + Size[1] * z));
            }

            GridCoordinate GetCoordinate(size_t index) const
            {
                const int cell = static_cast<int>(index);
                const int row = cell / Size[0];
                return {{cell % Size[0], row % Size[1], row / Size[1]}};
            }

            GridLayout Expanded(int extra) const
            {
                return {{{Size[0] + extra, Size[1] + extra, Size[2] + extra}}};
            }
        };

        struct VoxelGrid
        {
            DoubleVector Origin;
            GridLayout Layout;
            double Side = 0.0;
            VariableArray<size_t> Solid;

            double GetVoxelVolume() const { return Side * Side * Side; }
        };

        enum class VoxelState : uint8_t { Empty, Surface, Outside };

        DoubleVector ReadPosition(const CollisionFitInput& input, size_t vertex)
        {
            const size_t offset = vertex * 3;
            return {{input.Positions[offset], input.Positions[offset + 1], input.Positions[offset + 2]}};
        }

        void MarkTriangleVoxels(const DoubleVector (&triangle)[3], const GridLayout& layout,
                                const GridLayout& padded, VariableArray<VoxelState>& states)
        {
            // 格子座標では一辺が 1 なので、箱の各面を 1e-9 だけ広げる。
            constexpr double padding = 1e-9;
            constexpr double halfSide = 0.5 + padding;
            GridCoordinate first;
            GridCoordinate last;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                // 箱の 3 軸の分離判定を兼ねる。接する両側のセルを含める。
                const auto bounds = std::minmax({triangle[0][axis], triangle[1][axis], triangle[2][axis]});
                first[axis] = std::max(0, static_cast<int>(std::ceil(bounds.first - padding)) - 1);
                last[axis] = std::min(layout.Size[axis] - 1, static_cast<int>(std::floor(bounds.second + padding)));
            }
            if (first[0] == last[0] && first[1] == last[1] && first[2] == last[2] &&
                states[padded.GetIndex(first[0] + 1, first[1] + 1, first[2] + 1)] == VoxelState::Surface)
            {
                return;
            }

            const DoubleVector edges[] = {triangle[1] - triangle[0], triangle[2] - triangle[1], triangle[0] - triangle[2]};
            constexpr DoubleVector boxAxes[] = {{{1.0, 0.0, 0.0}}, {{0.0, 1.0, 0.0}}, {{0.0, 0.0, 1.0}}};
            constexpr size_t axisCount = 10;
            DoubleVector axes[axisCount] = {Cross(edges[0], edges[1])};
            size_t nextAxis = 1;
            for (const DoubleVector& edge : edges)
            {
                for (const DoubleVector& boxAxis : boxAxes)
                {
                    axes[nextAxis++] = Cross(edge, boxAxis);
                }
            }

            // 残る 10 軸では、広げた箱が重なる中心位置の範囲を先に求める。
            ProjectionRange ranges[axisCount];
            for (size_t axis = 0; axis < axisCount; ++axis)
            {
                for (const DoubleVector& point : triangle)
                {
                    ranges[axis].Include(Dot(point, axes[axis]));
                }
                const double radius = halfSide * (std::abs(axes[axis][0]) + std::abs(axes[axis][1]) + std::abs(axes[axis][2]));
                ranges[axis].Min -= radius;
                ranges[axis].Max += radius;
            }

            for (int z = first[2]; z <= last[2]; ++z)
            {
                for (int y = first[1]; y <= last[1]; ++y)
                {
                    for (int x = first[0]; x <= last[0]; ++x)
                    {
                        VoxelState& state = states[padded.GetIndex(x + 1, y + 1, z + 1)];
                        if (state == VoxelState::Surface)
                        {
                            continue;
                        }
                        const DoubleVector center{{x + 0.5, y + 0.5, z + 0.5}};
                        size_t axis = 0;
                        for (; axis < axisCount; ++axis)
                        {
                            const double projection = Dot(center, axes[axis]);
                            if (projection < ranges[axis].Min || projection > ranges[axis].Max)
                            {
                                break;
                            }
                        }
                        if (axis == axisCount)
                        {
                            state = VoxelState::Surface;
                        }
                    }
                }
            }
        }

        void MarkOutsideVoxels(const GridLayout& padded, VariableArray<VoxelState>& states)
        {
            VariableArray<size_t> queue;
            queue.reserve(states.size());
            states[0] = VoxelState::Outside;
            queue.push_back(0);
            for (size_t head = 0; head < queue.size(); ++head)
            {
                const GridCoordinate cell = padded.GetCoordinate(queue[head]);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    for (const int step : {-1, 1})
                    {
                        GridCoordinate neighbor = cell;
                        neighbor[axis] += step;
                        if (neighbor[axis] < 0 || neighbor[axis] >= padded.Size[axis])
                        {
                            continue;
                        }
                        const size_t index = padded.GetIndex(neighbor[0], neighbor[1], neighbor[2]);
                        if (states[index] == VoxelState::Empty)
                        {
                            states[index] = VoxelState::Outside;
                            queue.push_back(index);
                        }
                    }
                }
            }
        }

        VoxelGrid VoxelizeMesh(const CollisionFitInput& input)
        {
            VoxelGrid grid;
            ProjectionRange bounds[3];
            for (size_t vertex = 0; vertex < input.Positions.size() / 3; ++vertex)
            {
                const DoubleVector point = ReadPosition(input, vertex);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    bounds[axis].Include(point[axis]);
                }
            }
            grid.Side = std::max({bounds[0].Width(), bounds[1].Width(), bounds[2].Width()}) / VoxelResolution;
            if (grid.Side == 0.0)
            {
                return grid;
            }
            for (size_t axis = 0; axis < 3; ++axis)
            {
                grid.Origin[axis] = bounds[axis].Min;
                grid.Layout.Size[axis] = std::clamp(static_cast<int>(std::ceil(bounds[axis].Width() / grid.Side)), 1, VoxelResolution);
            }

            const GridLayout padded = grid.Layout.Expanded(2);
            VariableArray<VoxelState> states(padded.GetCount(), VoxelState::Empty);
            const double inverseSide = 1.0 / grid.Side;
            for (size_t offset = 0; offset < input.Indices.size(); offset += 3)
            {
                DoubleVector triangle[3];
                for (size_t corner = 0; corner < 3; ++corner)
                {
                    triangle[corner] = (ReadPosition(input, input.Indices[offset + corner]) - grid.Origin) * inverseSide;
                }
                MarkTriangleVoxels(triangle, grid.Layout, padded, states);
            }
            MarkOutsideVoxels(padded, states);

            grid.Solid.reserve(grid.Layout.GetCount());
            for (int z = 0; z < grid.Layout.Size[2]; ++z)
            {
                for (int y = 0; y < grid.Layout.Size[1]; ++y)
                {
                    for (int x = 0; x < grid.Layout.Size[0]; ++x)
                    {
                        if (states[padded.GetIndex(x + 1, y + 1, z + 1)] != VoxelState::Outside)
                        {
                            grid.Solid.push_back(grid.Layout.GetIndex(x, y, z));
                        }
                    }
                }
            }
            return grid;
        }

        struct CompoundPart
        {
            VariableArray<size_t> Voxels;
            CollisionFitShape Shape;
            double VolumeRatio = 0.0;
            bool bSplittable = true;
        };

        VariableArray<DoubleVector> GetVoxelCorners(const VoxelGrid& grid, Span<const size_t> voxels)
        {
            const GridLayout corners = grid.Layout.Expanded(1);
            VariableArray<uint8_t> used(corners.GetCount(), 0);
            for (const size_t voxel : voxels)
            {
                const GridCoordinate cell = grid.Layout.GetCoordinate(voxel);
                for (int corner = 0; corner < 8; ++corner)
                {
                    used[corners.GetIndex(cell[0] + (corner & 1), cell[1] + ((corner >> 1) & 1),
                                          cell[2] + (corner >> 2))] = 1;
                }
            }

            VariableArray<DoubleVector> offsets;
            offsets.reserve(std::min(used.size(), voxels.size() * 8));
            for (size_t index = 0; index < used.size(); ++index)
            {
                if (used[index])
                {
                    const GridCoordinate corner = corners.GetCoordinate(index);
                    offsets.push_back({{corner[0] * grid.Side, corner[1] * grid.Side, corner[2] * grid.Side}});
                }
            }
            return offsets;
        }

        void EncloseBoxCorners(CollisionFitShape& box, Span<const DoubleVector> corners, const DoubleVector& origin)
        {
            const DoubleVector centerOffset = origin - ToDouble(box.Center);
            const DoubleVector axes[] = {RotatedAxis(box.Rotation, Vector3::UnitX), RotatedAxis(box.Rotation, Vector3::UnitY),
                                         RotatedAxis(box.Rotation, Vector3::UnitZ)};
            DoubleVector half = ToDouble(box.Dimensions);
            for (const DoubleVector& corner : corners)
            {
                const DoubleVector delta = corner + centerOffset;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    half[axis] = std::max(half[axis], std::abs(Dot(delta, axes[axis])));
                }
            }
            box.Dimensions = {RoundUpToFloat(half[0]), RoundUpToFloat(half[1]), RoundUpToFloat(half[2])};
        }

        void EncloseCapsuleCorners(CollisionFitShape& capsule, Span<const DoubleVector> corners, const DoubleVector& origin)
        {
            const DoubleVector centerOffset = origin - ToDouble(capsule.Center);
            const DoubleVector axis = RotatedAxis(capsule.Rotation, Vector3::UnitY);
            const double halfHeight = capsule.Dimensions.y;
            const double radius = capsule.Dimensions.x;
            double radiusSquared = radius * radius;
            for (const DoubleVector& corner : corners)
            {
                // 球では半高が 0 なので、線分の最近点は中心になる。
                const DoubleVector delta = corner + centerOffset;
                const double along = std::clamp(Dot(delta, axis), -halfHeight, halfHeight);
                radiusSquared = std::max(radiusSquared, LengthSquared(delta - axis * along));
            }
            capsule.Dimensions.x = RoundUpToFloat(std::sqrt(radiusSquared));
        }

        double GetVolumeRatio(double solidVolume, double shapeVolume)
        {
            return shapeVolume > 0.0 ? solidVolume / shapeVolume : 0.0;
        }

        void FitCompoundPart(const VoxelGrid& grid, CompoundPart& part)
        {
            const VariableArray<DoubleVector> corners = GetVoxelCorners(grid, part.Voxels);
            const DoubleVector midpoint{{grid.Layout.Size[0] * grid.Side * 0.5, grid.Layout.Size[1] * grid.Side * 0.5,
                                         grid.Layout.Size[2] * grid.Side * 0.5}};
            // 格子の中央を基準にして、入力の平行移動で格子点の精度を落とさない。
            VariableArray<Vector3> points;
            points.reserve(corners.size());
            for (const DoubleVector& corner : corners)
            {
                points.push_back(ToVector3(corner - midpoint));
            }

            CollisionFitShape box = FitBox(points, {});
            CollisionFitShape capsule = FitCapsule(points, {CollisionCapsuleAxis::Pca, 1.0f});
            box.Center = ToVector3(grid.Origin + (midpoint + ToDouble(box.Center)));
            capsule.Center = ToVector3(grid.Origin + (midpoint + ToDouble(capsule.Center)));

            // 出力に保存する中心と寸法で、格子点を包むように補正する。
            const double solidVolume = static_cast<double>(part.Voxels.size()) * grid.GetVoxelVolume();
            double boxRatio = 0.0;
            if (IsFinite(box.Center) && IsFinite(box.Dimensions))
            {
                EncloseBoxCorners(box, corners, grid.Origin);
                boxRatio = GetVolumeRatio(solidVolume, GetShapeVolume(box));
            }
            double capsuleRatio = 0.0;
            if (IsFinite(capsule.Center) && IsFinite(capsule.Dimensions))
            {
                EncloseCapsuleCorners(capsule, corners, grid.Origin);
                capsuleRatio = GetVolumeRatio(solidVolume, GetShapeVolume(capsule));
            }
            part.Shape = capsuleRatio > boxRatio ? std::move(capsule) : std::move(box);
            part.VolumeRatio = std::max(boxRatio, capsuleRatio);
        }

        bool SplitCompoundPart(const GridLayout& layout, Span<const size_t> voxels,
                               CompoundPart& left, CompoundPart& right)
        {
            int counts[3][VoxelResolution]{};
            for (const size_t voxel : voxels)
            {
                const GridCoordinate cell = layout.GetCoordinate(voxel);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    ++counts[axis][cell[axis]];
                }
            }

            const int count = static_cast<int>(voxels.size());
            int64_t variance[3]{};
            for (size_t axis = 0; axis < 3; ++axis)
            {
                int64_t sum = 0;
                int64_t sumSquares = 0;
                for (int coordinate = 0; coordinate < layout.Size[axis]; ++coordinate)
                {
                    const int weighted = coordinate * counts[axis][coordinate];
                    sum += weighted;
                    sumSquares += coordinate * weighted;
                }
                // 共通の倍率を除いた分散。整数で計算し、同じ分散は同値になる。
                variance[axis] = count * sumSquares - sum * sum;
            }
            size_t axes[] = {0, 1, 2};
            std::sort(axes, axes + 3, [&variance](size_t a, size_t b)
            {
                return variance[a] == variance[b] ? a < b : variance[a] > variance[b];
            });

            for (const size_t axis : axes)
            {
                int cut = 0;
                int leftCount = 0;
                while (leftCount + counts[axis][cut] <= count / 2)
                {
                    leftCount += counts[axis][cut++];
                }
                if (leftCount == 0)
                {
                    // 中央値より小さい座標がなければ、中央値と同じ座標を左へ入れる。
                    leftCount = counts[axis][cut++];
                }
                if (leftCount == count)
                {
                    continue;
                }

                left.Voxels.reserve(static_cast<size_t>(leftCount));
                right.Voxels.reserve(static_cast<size_t>(count - leftCount));
                for (const size_t voxel : voxels)
                {
                    const GridCoordinate cell = layout.GetCoordinate(voxel);
                    (cell[axis] < cut ? left.Voxels : right.Voxels).push_back(voxel);
                }
                return true;
            }
            return false;
        }

        VariableArray<CollisionFitShape> FitCompound(VoxelGrid& grid, const CollisionCompoundOptions& options)
        {
            VariableArray<CompoundPart> parts;
            parts.reserve(options.MaxParts);
            parts.emplace_back().Voxels = std::move(grid.Solid);
            FitCompoundPart(grid, parts.front());
            while (parts.size() < options.MaxParts)
            {
                size_t selected = parts.size();
                double lowestRatio = options.MinVolumeRatio;
                for (size_t index = 0; index < parts.size(); ++index)
                {
                    const CompoundPart& part = parts[index];
                    if (part.bSplittable && part.Voxels.size() >= 2 && part.VolumeRatio < lowestRatio)
                    {
                        selected = index;
                        lowestRatio = part.VolumeRatio;
                    }
                }
                if (selected == parts.size())
                {
                    break;
                }

                CompoundPart left;
                CompoundPart right;
                if (!SplitCompoundPart(grid.Layout, parts[selected].Voxels, left, right))
                {
                    parts[selected].bSplittable = false;
                    continue;
                }

                FitCompoundPart(grid, left);
                FitCompoundPart(grid, right);
                parts[selected] = std::move(left);
                parts.insert(parts.begin() + selected + 1, std::move(right));
            }

            VariableArray<CollisionFitShape> shapes;
            shapes.reserve(parts.size());
            for (CompoundPart& part : parts)
            {
                shapes.push_back(std::move(part.Shape));
            }
            return shapes;
        }
    }

    CollisionFitResult FitCollision(const CollisionFitInput& input, const CollisionFitOptions& options)
    {
        CollisionFitResult result;
        result.Status = ValidateInput(input);
        if (!result.Succeeded())
        {
            return result;
        }
        if (!ValidateOptions(options))
        {
            result.Status = CollisionFitStatus::InvalidOptions;
            return result;
        }
        if (options.Mode == CollisionFitMode::PerBoneCapsules)
        {
            result.Status = ValidateSkin(input);
            if (!result.Succeeded())
            {
                return result;
            }
        }

        VoxelGrid grid = VoxelizeMesh(input);
        const double solidVolume = static_cast<double>(grid.Solid.size()) * grid.GetVoxelVolume();
        const bool bFitCompound = options.Mode == CollisionFitMode::Compound && grid.Side > 0.0;
        const PointSet pointSet = bFitCompound || options.Mode == CollisionFitMode::Convex ? PointSet{} : BuildPointSet(input, options);
        const Span<const Vector3> points = pointSet.Points;
        switch (options.Mode)
        {
        case CollisionFitMode::Box:
            result.Shapes.push_back(FitBox(points, options.Box));
            break;
        case CollisionFitMode::Capsule:
            result.Shapes.push_back(FitCapsule(points, options.Capsule));
            break;
        case CollisionFitMode::Sphere:
            result.Shapes.push_back(FitSphere(points, options.Seed));
            break;
        case CollisionFitMode::PerBoneCapsules:
            result.Shapes = FitBoneCapsules(input, pointSet, options);
            if (result.Shapes.empty())
            {
                result.Status = CollisionFitStatus::NoBoneShapes;
            }
            break;
        case CollisionFitMode::Compound:
            if (bFitCompound)
            {
                result.Shapes = FitCompound(grid, options.Compound);
            }
            else
            {
                result.Shapes.push_back(FitBox(points, options.Box));
            }
            break;
        case CollisionFitMode::Convex:
            result.Status = CollisionFitStatus::NotImplemented;
            break;
        }

        double totalVolume = 0.0;
        for (const CollisionFitShape& shape : result.Shapes)
        {
            if (!IsFinite(shape.Center) || !IsFinite(shape.Dimensions))
            {
                // 有限な入力でも、当てはめた中心や寸法が出力型の範囲を超える場合がある。
                return {};
            }
            totalVolume += GetShapeVolume(shape);
        }
        result.SolidVolume = ToFloat(solidVolume);
        result.ShapeVolume = ToFloat(totalVolume);
        result.VolumeRatio = ToFloat(GetVolumeRatio(solidVolume, totalVolume));
        return result;
    }

    const char* GetCollisionFitStatusName(CollisionFitStatus status) noexcept
    {
        switch (status)
        {
        case CollisionFitStatus::Success: return "Success";
        case CollisionFitStatus::InvalidInput: return "InvalidInput";
        case CollisionFitStatus::InvalidOptions: return "InvalidOptions";
        case CollisionFitStatus::NoGeometry: return "NoGeometry";
        case CollisionFitStatus::MissingSkin: return "MissingSkin";
        case CollisionFitStatus::NoBoneShapes: return "NoBoneShapes";
        case CollisionFitStatus::DegenerateHull: return "DegenerateHull";
        case CollisionFitStatus::NotImplemented: return "NotImplemented";
        }
        return "Unknown";
    }
}
