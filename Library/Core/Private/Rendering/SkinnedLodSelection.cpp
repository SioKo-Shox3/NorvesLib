#include "Rendering/SkinnedLodSelection.h"

#include "Rendering/CameraViewConstants.h"
#include "Rendering/DrawCommand.h"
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

    bool IsSkinnedDrawInView(const DrawCommand& command, const SkinnedViewFrustum& frustum)
    {
        if (command.Draw.PayloadKind != DrawPayloadKind::Skinned || !command.Skinned.bHasLocalBounds)
        {
            return true;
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
        float maxScale = 0.0f;
        // 行ベクトル規約の各基底の長さ。並進は 3 行目にあり、スケールに含めない。
        for (int rowIndex = 0; rowIndex < 3; ++rowIndex)
        {
            const Math::Vector4 row = world.GetRow(rowIndex);
            const float scale = std::hypot(row.x, row.y, row.z);
            if (!std::isfinite(scale))
            {
                return 1.0f;
            }
            maxScale = std::max(maxScale, scale);
        }
        return maxScale;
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

    void BuildSkinnedPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::VariableArray<SkinnedPartDraw>& outPartDraws)
    {
        outPartDraws.clear();
        if (tables.Lods.empty())
        {
            return;
        }

        const uint32_t lodCount = static_cast<uint32_t>(
            std::min<size_t>(tables.Lods.size(), Skeletal::MaximumSkinLodCount));
        for (size_t partIndex = 0; partIndex < tables.Parts.size(); ++partIndex)
        {
            const auto& part = tables.Parts[partIndex];
            if (part.SubMeshIndex != subMeshIndex)
            {
                continue;
            }

            // 部位の LOD は表全体の部位番号で引く。入力が足りない部位は LOD0 で描く。
            const uint32_t requestedLod = partIndex < partLods.size() ? partLods[partIndex] : 0u;
            const uint32_t lod = std::min(requestedLod, lodCount - 1);
            const auto& range = part.LodRanges[lod];
            if (range.IndexCount == 0)
            {
                continue;
            }

            if (!outPartDraws.empty())
            {
                auto& previous = outPartDraws.back();
                const uint64_t previousEnd = static_cast<uint64_t>(previous.FirstIndex) + previous.IndexCount;
                // 全 LOD 共通の索引上で、同じ LOD の連続する範囲を一つにまとめる。
                if (previous.Lod == lod && previousEnd == range.FirstIndex &&
                    range.IndexCount <= UINT32_MAX - previous.IndexCount)
                {
                    previous.IndexCount += range.IndexCount;
                    continue;
                }
            }
            outPartDraws.push_back({range.FirstIndex, range.IndexCount, lod});
        }
    }
} // namespace NorvesLib::Core::Rendering
