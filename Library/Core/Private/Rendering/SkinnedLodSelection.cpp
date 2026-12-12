#include "Rendering/SkinnedLodSelection.h"

#include "Rendering/CameraViewConstants.h"
#include "Rendering/DrawCommand.h"
#include "Rendering/VertexAnimation.h"
#include "Math/GeometryIntersection.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsFiniteVector(const Math::Vector3& vector)
        {
            return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
        }

        bool IsFiniteVector(const Math::Vector4& vector)
        {
            return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z) &&
                std::isfinite(vector.w);
        }

        bool IsFiniteMatrix(const Math::Matrix4x4& matrix)
        {
            for (int row = 0; row < 4; ++row)
            {
                if (!IsFiniteVector(matrix.GetRow(row)))
                {
                    return false;
                }
            }
            return true;
        }

        bool IsValidBounds(const Math::AABB& bounds)
        {
            return IsFiniteVector(bounds.Min) && IsFiniteVector(bounds.Max) &&
                bounds.Min.x <= bounds.Max.x && bounds.Min.y <= bounds.Max.y && bounds.Min.z <= bounds.Max.z;
        }
    } // namespace

    SkinnedViewFrustum MakeSkinnedViewFrustum(const Math::Matrix4x4& viewProjection)
    {
        SkinnedViewFrustum result;
        if (!IsFiniteMatrix(viewProjection))
        {
            return result;
        }
        result.Planes = Math::MatrixUtils::ExtractClipSpaceFrustumPlanes(
            viewProjection, Math::ClipSpaceDepthRange::ZeroToOne);
        for (const auto& plane : result.Planes.Planes)
        {
            if (!IsFiniteVector(plane))
            {
                return result;
            }
        }
        result.bValid = true;
        return result;
    }

    bool ComputeSkinnedWorldBounds(const Math::AABB& localBounds, const Math::Matrix4x4& worldMatrix,
        Math::AABB& outWorldBounds)
    {
        if (!IsValidBounds(localBounds) || !IsFiniteMatrix(worldMatrix))
        {
            return false;
        }
        const Math::Vector3 center = Math::MatrixUtils::TransformPointRowVector(worldMatrix, localBounds.Center());
        const Math::Vector3 half = Math::MatrixUtils::AbsUpper3x3TransformExtentsRowVector(
            worldMatrix, localBounds.HalfExtents());
        if (!IsFiniteVector(center) || !IsFiniteVector(half))
        {
            return false;
        }
        const Math::AABB bounds = Math::AABB::FromCenterExtents(center, half);
        if (!IsValidBounds(bounds))
        {
            return false;
        }
        outWorldBounds = bounds;
        return true;
    }

    bool SelectSkinnedPartLocalBounds(Container::Span<const Math::AABB> partBounds, size_t tablePartCount, size_t partIndex,
        const Math::AABB& wholeBounds, bool bHasWholeBounds, Math::AABB& outLocalBounds)
    {
        if (partBounds.size() == tablePartCount && partIndex < tablePartCount && IsValidBounds(partBounds[partIndex]))
        {
            outLocalBounds = partBounds[partIndex];
            return true;
        }
        if (bHasWholeBounds)
        {
            outLocalBounds = wholeBounds;
            return true;
        }
        return false;
    }

    bool ComputeSkinnedPartWorldBounds(const DrawCommand& command, size_t tablePartCount, size_t partIndex,
        Math::AABB& outWorldBounds)
    {
        const auto& skinned = command.Skinned;
        Math::AABB localBounds;
        return SelectSkinnedPartLocalBounds(skinned.PartBounds, tablePartCount, partIndex,
                   skinned.LocalBounds, skinned.bHasLocalBounds, localBounds) &&
            ComputeSkinnedWorldBounds(localBounds, command.Draw.WorldMatrix, outWorldBounds);
    }

    bool IsSkinnedBoundsInView(const Math::AABB& localBounds, const Math::Matrix4x4& worldMatrix,
        const SkinnedViewFrustum& frustum)
    {
        Math::AABB worldBounds;
        if (!frustum.bValid || !ComputeSkinnedWorldBounds(localBounds, worldMatrix, worldBounds))
        {
            return true;
        }
        Math::Frustum geometryFrustum;
        for (int index = 0; index < 6; ++index)
        {
            const Math::Vector4& plane = frustum.Planes.Planes[index];
            if (!IsFiniteVector(plane))
            {
                return true;
            }
            // クリップ空間の ax + by + cz + d に対し、Plane は dot(Normal, p) - Distance。
            geometryFrustum.Planes[index].Normal = Math::Vector3(plane.x, plane.y, plane.z);
            geometryFrustum.Planes[index].Distance = -plane.w;
        }
        return Math::FrustumIntersectsAABB(geometryFrustum, worldBounds);
    }

    bool ShouldExpandSkinnedDrawForVertexAnimationTest(const DrawCommand& command, bool bVertexAnimationTestDisplacement)
    {
        return bVertexAnimationTestDisplacement && command.Draw.ShadingParams[2] >= 0.5f &&
               !command.Skinned.PartBounds.empty();
    }

    bool IsSkinnedDrawInView(const DrawCommand& command, const SkinnedViewFrustum& frustum,
        bool bVertexAnimationTestDisplacement)
    {
        if (command.Draw.PayloadKind != DrawPayloadKind::Skinned || !command.Skinned.bHasLocalBounds)
        {
            return true;
        }
        if (ShouldExpandSkinnedDrawForVertexAnimationTest(command, bVertexAnimationTestDisplacement))
        {
            Math::AABB worldBounds;
            if (!ComputeSkinnedWorldBounds(command.Skinned.LocalBounds, command.Draw.WorldMatrix, worldBounds))
            {
                return true;
            }
            ExpandBoundsForVertexAnimationTest(worldBounds, true, command.Draw.ShadingParams[2]);
            return IsSkinnedBoundsInView(worldBounds, Math::Matrix4x4::Identity, frustum);
        }
        return IsSkinnedBoundsInView(command.Skinned.LocalBounds, command.Draw.WorldMatrix, frustum);
    }

    SkinnedLodView MakeSkinnedLodView(const CameraViewConstants& camera, uint32_t viewportHeightPixels)
    {
        const float verticalFov = camera.FieldOfViewRadians;
        if (!camera.bHasCamera || viewportHeightPixels == 0 || !std::isfinite(verticalFov) || verticalFov <= 0.0f)
        {
            return {};
        }

        const Math::Vector3 position(camera.CameraPosition[0], camera.CameraPosition[1], camera.CameraPosition[2]);
        return {position, verticalFov, static_cast<float>(viewportHeightPixels), IsFiniteVector(position)};
    }

    float ComputeSkinnedMaxWorldScale(const Math::Matrix4x4& world)
    {
        // 並進を除いた上 3×3 の M から、MᵀM の対角と上三角を倍精度で求める。
        double xx = 0.0;
        double yy = 0.0;
        double zz = 0.0;
        double xy = 0.0;
        double xz = 0.0;
        double yz = 0.0;
        double maxRowLengthSquared = 0.0;
        for (int rowIndex = 0; rowIndex < 3; ++rowIndex)
        {
            const Math::Vector4 row = world.GetRow(rowIndex);
            const double x = row.x;
            const double y = row.y;
            const double z = row.z;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            {
                return 1.0f;
            }

            xx += x * x;
            yy += y * y;
            zz += z * z;
            xy += x * y;
            xz += x * z;
            yz += y * z;
            maxRowLengthSquared = std::max(maxRowLengthSquared, x * x + y * y + z * z);
        }

        // 対角行列では対角の最大値が固有値。対角は各列の長さの二乗でもある。
        double maxEigenvalue = std::max({xx, yy, zz});
        const double offDiagonalSquared = xy * xy + xz * xz + yz * yz;
        if (offDiagonalSquared > 0.0)
        {
            // 平均固有値を引き、フロベニウスノルムに基づく係数で正規化し、三角関数の式を使う。
            const double mean = (xx + yy + zz) / 3.0;
            const double centeredX = xx - mean;
            const double centeredY = yy - mean;
            const double centeredZ = zz - mean;
            const double spread = std::sqrt(
                (centeredX * centeredX + centeredY * centeredY + centeredZ * centeredZ + 2.0 * offDiagonalSquared) / 6.0);
            const double nx = centeredX / spread;
            const double ny = centeredY / spread;
            const double nz = centeredZ / spread;
            const double nxy = xy / spread;
            const double nxz = xz / spread;
            const double nyz = yz / spread;
            const double determinant =
                nx * ny * nz + 2.0 * nxy * nxz * nyz - nx * nyz * nyz - ny * nxz * nxz - nz * nxy * nxy;
            const double angle = std::acos(std::clamp(determinant * 0.5, -1.0, 1.0)) / 3.0;
            maxEigenvalue = std::max(mean + 2.0 * spread * std::cos(angle), maxEigenvalue);
        }

        // 丸めで行や列の最大長を下回らないようにする。
        const double scale = std::sqrt(std::max(maxEigenvalue, maxRowLengthSquared));
        return std::isfinite(scale) && scale <= std::numeric_limits<float>::max() ? static_cast<float>(scale) : 1.0f;
    }

    float ComputeSkinnedBoundsDistance(const Math::AABB& worldBounds, const Math::Vector3& point)
    {
        return std::sqrt(Math::Detail::PointAABBDistanceSquared(point, worldBounds));
    }

    float ComputeSkinnedScreenErrorPixels(float errorObjectUnits, float maxWorldScale, float distance,
        const SkinnedLodView& view)
    {
        constexpr float minimumDistanceMeters = 1.0e-4f;
        if (!view.bValid || !(distance > minimumDistanceMeters))
        {
            return std::numeric_limits<float>::infinity();
        }

        const float tanHalfFov = std::tan(view.VerticalFieldOfViewRadians * 0.5f);
        if (!(tanHalfFov > 0.0f))
        {
            return std::numeric_limits<float>::infinity();
        }

        // 誤差（オブジェクト空間の単位）× 最大スケールでワールド空間の誤差（m）を求める。
        // 誤差（m）× 画面の高さ（px）÷ 視錐台の高さ（2 × 距離（m）× tan(縦画角 / 2)）。
        return errorObjectUnits * maxWorldScale * view.ViewportHeightPixels / (2.0f * distance * tanHalfFov);
    }

    uint32_t UpdateSkinnedGBufferLod(uint32_t currentLod, Container::Span<const Skeletal::SkinLodV1> lods,
        float maxWorldScale, float distance, const SkinnedLodView& view, const SkinnedLodSettings& settings)
    {
        if (lods.empty())
        {
            return 0;
        }

        const uint32_t lastLod = static_cast<uint32_t>(lods.size() - 1);
        uint32_t lod = std::min(currentLod, lastLod);
        const float coarsenThreshold = settings.ScreenErrorThresholdPixels * settings.CoarsenFactor;
        const float refineThreshold = settings.ScreenErrorThresholdPixels * settings.RefineFactor;

        // 次の LOD で粗くする条件と、現在の LOD で細かくする条件を順に判定する。
        // 返した LOD から同じ入力で更新しても同じ LOD に落ち着く（不動点）。
        while (lod < lastLod &&
               ComputeSkinnedScreenErrorPixels(lods[lod + 1].MaxError, maxWorldScale, distance, view) <= coarsenThreshold)
        {
            ++lod;
        }
        while (lod > 0 &&
               ComputeSkinnedScreenErrorPixels(lods[lod].MaxError, maxWorldScale, distance, view) > refineThreshold)
        {
            --lod;
        }
        return lod;
    }

    float ComputeSkinnedCubeFaceTexelMeters(const Math::Vector3& boundsCenter, float boundsRadius,
        const Math::Vector3& lightPosition, uint32_t faceResolution)
    {
        if (faceResolution == 0 || !IsFiniteVector(boundsCenter) || !IsFiniteVector(lightPosition))
        {
            return 0.0f;
        }

        const double dx = static_cast<double>(boundsCenter.x) - lightPosition.x;
        const double dy = static_cast<double>(boundsCenter.y) - lightPosition.y;
        const double dz = static_cast<double>(boundsCenter.z) - lightPosition.z;
        const double distance = std::max({std::abs(dx), std::abs(dy), std::abs(dz)}) - boundsRadius;
        const double texelWorldMeters = 2.0 * distance / faceResolution;
        return texelWorldMeters > 0.0 && texelWorldMeters <= std::numeric_limits<float>::max()
            ? static_cast<float>(texelWorldMeters) : 0.0f;
    }

    uint32_t SelectSkinnedShadowLod(uint32_t gbufferLod, Container::Span<const Skeletal::SkinLodV1> lods,
        float maxWorldScale, float texelWorldMeters, const SkinnedLodSettings& settings)
    {
        if (!std::isfinite(texelWorldMeters) || texelWorldMeters <= 0.0f)
        {
            return gbufferLod;
        }

        // オブジェクト空間の誤差に最大スケールを掛け、1 テクセルあたりの許容誤差（m）と比べる。
        const float maxErrorMeters = texelWorldMeters * settings.ShadowErrorPerTexel;
        for (uint32_t lod = static_cast<uint32_t>(lods.size()); lod > gbufferLod;)
        {
            --lod;
            if (lods[lod].MaxError * maxWorldScale <= maxErrorMeters)
            {
                return lod;
            }
        }
        return gbufferLod;
    }

    uint32_t ApplySkinnedLodLimits(uint32_t lod, uint32_t lodCount, uint32_t minLod, int32_t forcedLod)
    {
        if (lodCount == 0)
        {
            return 0;
        }
        const uint32_t requestedLod = forcedLod >= 0 ? static_cast<uint32_t>(forcedLod) : std::max(lod, minLod);
        return std::min(requestedLod, lodCount - 1);
    }

    namespace
    {
        bool AppendSkinnedPartDraw(const Skeletal::SkinPartV1& part, size_t partIndex, uint32_t lodCount,
            Container::Span<const uint8_t> partLods, bool bCanMerge,
            Container::VariableArray<SkinnedPartDraw>& outPartDraws)
        {
            // 部位の LOD は表全体の部位番号で引く。入力が足りない部位は LOD0 で描く。
            const uint32_t requestedLod = partIndex < partLods.size() ? partLods[partIndex] : 0u;
            const uint32_t lod = std::min(requestedLod, lodCount - 1);
            const auto& range = part.LodRanges[lod];
            if (range.IndexCount == 0)
            {
                return false;
            }

            if (bCanMerge && !outPartDraws.empty())
            {
                auto& previous = outPartDraws.back();
                const uint64_t previousEnd = static_cast<uint64_t>(previous.FirstIndex) + previous.IndexCount;
                // 全 LOD 共通の索引上で、同じ LOD の連続する範囲を一つにまとめる。
                if (previous.Lod == lod && previousEnd == range.FirstIndex &&
                    range.IndexCount <= UINT32_MAX - previous.IndexCount)
                {
                    previous.IndexCount += range.IndexCount;
                    return true;
                }
            }
            outPartDraws.push_back({range.FirstIndex, range.IndexCount, lod});
            return true;
        }
    } // namespace

    void BuildSkinnedPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        Container::Span<const uint8_t> partVisible)
    {
        outPartDraws.clear();
        if (tables.Lods.empty())
        {
            return;
        }

        const uint32_t lodCount = static_cast<uint32_t>(
            std::min<size_t>(tables.Lods.size(), Skeletal::MaximumSkinLodCount));
        bool bCanMerge = true;
        for (size_t partIndex = 0; partIndex < tables.Parts.size(); ++partIndex)
        {
            const auto& part = tables.Parts[partIndex];
            if (part.SubMeshIndex != subMeshIndex)
            {
                continue;
            }

            if (partIndex < partVisible.size() && partVisible[partIndex] == 0)
            {
                bCanMerge = false;
                continue;
            }

            if (AppendSkinnedPartDraw(part, partIndex, lodCount, partLods, bCanMerge, outPartDraws))
            {
                bCanMerge = true;
            }
        }
    }

    void BuildSkinnedPartDrawsFrontToBack(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::Span<const uint8_t> partVisible,
        Container::Span<const float> partDistances, Container::VariableArray<uint32_t>& scratchOrder,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws)
    {
        scratchOrder.clear();
        outPartDraws.clear();
        const uint32_t lodCount = static_cast<uint32_t>(
            std::min<size_t>(tables.Lods.size(), Skeletal::MaximumSkinLodCount));
        if (lodCount == 0)
        {
            return;
        }

        for (size_t partIndex = 0; partIndex < tables.Parts.size(); ++partIndex)
        {
            if (tables.Parts[partIndex].SubMeshIndex == subMeshIndex &&
                (partIndex >= partVisible.size() || partVisible[partIndex] != 0))
            {
                scratchOrder.push_back(static_cast<uint32_t>(partIndex));
            }
        }

        const auto distanceForPart = [partDistances](uint32_t partIndex)
        {
            if (partIndex < partDistances.size() && !std::isnan(partDistances[partIndex]))
            {
                return partDistances[partIndex];
            }
            return std::numeric_limits<float>::infinity();
        };
        if (scratchOrder.size() > 1)
        {
            std::sort(scratchOrder.begin(), scratchOrder.end(), [&distanceForPart](uint32_t left, uint32_t right)
            {
                const float leftDistance = distanceForPart(left);
                const float rightDistance = distanceForPart(right);
                return leftDistance == rightDistance ? left < right : leftDistance < rightDistance;
            });
        }

        for (const uint32_t partIndex : scratchOrder)
        {
            AppendSkinnedPartDraw(tables.Parts[partIndex], partIndex, lodCount, partLods, true, outPartDraws);
        }
    }

    void BuildSkinnedShadowPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> gbufferPartLods, float maxWorldScale, float shadowTexelWorldMeters,
        uint32_t minLod, int32_t forcedLod, Container::VariableArray<uint8_t>& scratchPartLods,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws, const SkinnedLodSettings& settings,
        Container::Span<const uint8_t> partVisible)
    {
        scratchPartLods.resize(tables.Parts.size());
        const uint32_t lodCount = static_cast<uint32_t>(
            std::min<size_t>(tables.Lods.size(), Skeletal::MaximumSkinLodCount));
        if (lodCount == 0)
        {
            outPartDraws.clear();
            return;
        }

        const Container::Span<const Skeletal::SkinLodV1> lods(tables.Lods.data(), lodCount);
        for (size_t partIndex = 0; partIndex < tables.Parts.size(); ++partIndex)
        {
            if (tables.Parts[partIndex].SubMeshIndex != subMeshIndex)
            {
                continue;
            }

            const uint32_t requestedLod = partIndex < gbufferPartLods.size() ? gbufferPartLods[partIndex] : 0u;
            const uint32_t gbufferLod = std::min(requestedLod, lodCount - 1);
            uint32_t drawLod = gbufferLod;
            if (shadowTexelWorldMeters > 0.0f)
            {
                const uint32_t shadowLod =
                    SelectSkinnedShadowLod(gbufferLod, lods, maxWorldScale, shadowTexelWorldMeters, settings);
                drawLod = ApplySkinnedLodLimits(shadowLod, lodCount, minLod, forcedLod);
            }
            scratchPartLods[partIndex] = static_cast<uint8_t>(drawLod);
        }

        BuildSkinnedPartDraws(tables, subMeshIndex, scratchPartLods, outPartDraws, partVisible);
    }
} // namespace NorvesLib::Core::Rendering
