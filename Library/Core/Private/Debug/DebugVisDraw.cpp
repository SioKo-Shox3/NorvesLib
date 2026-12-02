#include "Debug/DebugVisDraw.h"
#include "Debug/DebugConfig.h"

// 草の可視化によるサンプリングと線の生成を Release に入れない。
#if NORVES_BUILD_DEVELOPMENT
#include "Math/Vector4.h"
#include "Rendering/DebugDrawQueue.h"
#include "Vegetation/GrassField.h"

#include <cmath>
#endif

namespace NorvesLib::Debug
{
    uint32_t SubmitGrassDebug(const Core::Vegetation::GrassField& field, const Math::Vector3& center,
                              Core::Rendering::DebugDrawQueue& queue)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!std::isfinite(center.x) || !std::isfinite(center.z) || field.GetChunkCount() == 0u)
        {
            return 0u;
        }

        // 格子を世界の座標にそろえ、カメラが動いても線が泳がないようにする
        const int32_t halfCount = static_cast<int32_t>(kGrassDebugRadiusMeters / kGrassDebugSpacingMeters);
        const float originX = std::floor(center.x / kGrassDebugSpacingMeters) * kGrassDebugSpacingMeters;
        const float originZ = std::floor(center.z / kGrassDebugSpacingMeters) * kGrassDebugSpacingMeters;
        const float radiusSquared = kGrassDebugRadiusMeters * kGrassDebugRadiusMeters;

        uint32_t lineCount = 0u;
        for (int32_t iz = -halfCount; iz <= halfCount; ++iz)
        {
            for (int32_t ix = -halfCount; ix <= halfCount; ++ix)
            {
                const float offsetX = static_cast<float>(ix) * kGrassDebugSpacingMeters;
                const float offsetZ = static_cast<float>(iz) * kGrassDebugSpacingMeters;
                if (offsetX * offsetX + offsetZ * offsetZ > radiusSquared)
                {
                    continue;
                }
                const float x = originX + offsetX;
                const float z = originZ + offsetZ;
                const Core::Vegetation::GrassSample sample = field.Sample(x, z);
                if (!sample.bValid || !(sample.Density > 0.0f) || !(sample.HeightMeters > 0.0f))
                {
                    continue;
                }
                // QueryTopHeight は地面の高さ + 草丈
                const float topY = field.QueryTopHeight(x, z);
                if (!std::isfinite(topY))
                {
                    continue;
                }
                const float density = sample.Density < 1.0f ? sample.Density : 1.0f;
                const Math::Vector4 color(0.2f + 0.6f * density, 0.6f + 0.4f * density, 0.2f, 1.0f);
                queue.AddLine(Math::Vector3(x, topY - sample.HeightMeters, z), Math::Vector3(x, topY, z), color);
                ++lineCount;
            }
        }
        return lineCount;
#else
        (void)field;
        (void)center;
        (void)queue;
        return 0u;
#endif
    }
} // namespace NorvesLib::Debug
