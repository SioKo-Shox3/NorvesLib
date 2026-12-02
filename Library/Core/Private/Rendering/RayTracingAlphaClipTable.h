#pragma once

#include "Rendering/FramePacket.h"
#include "Container/VariableArray.h"
#include "RHI/ITexture.h"

namespace NorvesLib::Core::Rendering
{
    inline constexpr uint32_t RayTracingAlphaTextureCapacity = 64u;
    inline constexpr uint32_t RayTracingAlphaTextureSparseBit = 0x40000000u; // bit30 は sparse テクスチャの印。
    inline constexpr uint32_t RayTracingAlphaTextureIndexMask = 0x3FFFFFFFu;
    inline constexpr uint32_t RayTracingAlphaClipFlagEnabled = 1u;
    inline constexpr uint32_t RayTracingAlphaVertexMinimumStride = 32u; // 位置3・法線3・UV2。

    /// GPU の1インスタンス分の切り抜き情報。GLSL の uvec4 alphaClip と同じ並び。
    struct RayTracingAlphaClipGpuData
    {
        uint32_t Texture = 0u; // 表の番号と sparse の印。
        float Cutoff = 0.5f;
        float CoverageMultiplier = 1.0f;
        uint32_t Flags = 0u; // bit0 が立っていれば切り抜く。
    };
    static_assert(sizeof(RayTracingAlphaClipGpuData) == 16u);

    /// フレームごとの切り抜き用アルベドの表。解決前に Reset で0番へ白のテクスチャを置く。
    class RayTracingAlphaTextureTable
    {
    public:
        void Reset(const RHI::TexturePtr& defaultWhiteTexture)
        {
            m_Textures.clear();
            m_Textures.push_back(defaultWhiteTexture);
            m_bOverflowed = false;
        }

        /// 重複を除いて番号と sparse の印を返す。テクスチャが無ければ0番を使う。
        bool TryResolve(const RHI::TexturePtr& texture, uint32_t& outIndex)
        {
            outIndex = 0u;
            if (!texture)
            {
                return true;
            }

            const uint32_t sparseBit = texture->IsSparse() ? RayTracingAlphaTextureSparseBit : 0u;
            for (uint32_t index = 0u; index < m_Textures.size(); ++index)
            {
                if (m_Textures[index] == texture)
                {
                    outIndex = index | sparseBit;
                    return true;
                }
            }

            if (m_Textures.size() >= RayTracingAlphaTextureCapacity)
            {
                m_bOverflowed = true;
                return false;
            }

            const uint32_t index = static_cast<uint32_t>(m_Textures.size());
            m_Textures.push_back(texture);
            outIndex = index | sparseBit;
            return true;
        }

        const Container::VariableArray<RHI::TexturePtr>& GetTextures() const
        {
            return m_Textures;
        }

        bool HasOverflowed() const
        {
            return m_bOverflowed;
        }

    private:
        Container::VariableArray<RHI::TexturePtr> m_Textures;
        bool m_bOverflowed = false;
    };

    /// UV を読める切り抜き材質に情報を付ける。表が満ちていた場合は当たりとして数える。
    inline RayTracingAlphaClipGpuData MakeRayTracingAlphaClipGpuData(const RayTracingSceneInstanceSnapshot& snapshot,
                                                                     const RHI::TexturePtr& albedo,
                                                                     RayTracingAlphaTextureTable& table)
    {
        RayTracingAlphaClipGpuData data;
        if (!snapshot.Material.bAlphaMasked || snapshot.bGeometryOpaque ||
            snapshot.VertexStride < RayTracingAlphaVertexMinimumStride || snapshot.VertexStride % 4u != 0u)
        {
            return data;
        }

        if (table.TryResolve(albedo, data.Texture))
        {
            data.Cutoff = snapshot.Material.AlphaCutoff;
            data.CoverageMultiplier = snapshot.Material.AlphaCoverageMultiplier;
            data.Flags = RayTracingAlphaClipFlagEnabled;
        }
        return data;
    }
} // namespace NorvesLib::Core::Rendering
