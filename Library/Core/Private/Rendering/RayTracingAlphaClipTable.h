// RT の影・RTGI・DDGI が共有する切り抜き用のテクスチャ表を定義する。
// インスタンスごとの切り抜き情報を作り、テクスチャ表を記述子セットへ束縛する。
#pragma once

#include "Rendering/FramePacket.h"
#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/ITexture.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    // RHI が 1 binding の配列に受ける要素数の上限（MaxDescriptorBindingArrayCount）と同じ容量。シェーダーの RAY_ALPHA_TEXTURE_CAPACITY と一致させる。
    inline constexpr uint32_t RayTracingAlphaTextureCapacity = 1024u;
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
            m_TextureIndices.clear();
            m_Textures.clear();
            m_Textures.push_back(defaultWhiteTexture);
            m_TextureIndices.emplace(defaultWhiteTexture.get(), 0u);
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
            const auto existing = m_TextureIndices.find(texture.get());
            if (existing != m_TextureIndices.end())
            {
                outIndex = existing->second | sparseBit;
                return true;
            }

            if (m_Textures.size() >= RayTracingAlphaTextureCapacity)
            {
                m_bOverflowed = true;
                return false;
            }

            const uint32_t index = static_cast<uint32_t>(m_Textures.size());
            m_Textures.push_back(texture);
            m_TextureIndices.emplace(texture.get(), index);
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
        Container::UnorderedMap<const RHI::ITexture*, uint32_t> m_TextureIndices;
        bool m_bOverflowed = false;
    };

    /// 記述子セットの配列 binding にテクスチャ表を束縛する。記述子セットごとに 1 つ持つ。
    /// 同じセット・binding・サンプラーには差分だけを書き、それ以外は表の外を 0 番の白で埋めて全要素を書く。
    class RayTracingAlphaTextureBindings
    {
    public:
        bool Bind(const RHI::DescriptorSetPtr& descriptorSet, uint32_t binding,
                  const RayTracingAlphaTextureTable& table, const RHI::SamplerPtr& sampler)
        {
            const auto& textures = table.GetTextures();
            if (!descriptorSet || !sampler || textures.empty() || !textures[0])
            {
                Reset();
                return false;
            }

            const bool bWriteAll = m_DescriptorSet != descriptorSet ||
                                   m_Binding != binding ||
                                   m_Sampler != sampler;
            if (bWriteAll)
            {
                m_BoundTextures.resize(RayTracingAlphaTextureCapacity);
            }

            for (uint32_t index = 0u; index < RayTracingAlphaTextureCapacity; ++index)
            {
                const auto& texture = index < textures.size() ? textures[index] : textures[0];
                if (!bWriteAll && m_BoundTextures[index] == texture)
                {
                    continue;
                }

                if (!descriptorSet->BindTextureArrayElement(binding, index, texture, sampler))
                {
                    Reset();
                    return false;
                }
                m_BoundTextures[index] = texture;
            }

            m_DescriptorSet = descriptorSet;
            m_Binding = binding;
            m_Sampler = sampler;
            return true;
        }

        /// 次の Bind で全要素を書き直す。
        void Reset()
        {
            m_DescriptorSet.reset();
            m_Sampler.reset();
            m_BoundTextures.clear();
        }

    private:
        RHI::DescriptorSetPtr m_DescriptorSet;
        RHI::SamplerPtr m_Sampler;
        uint32_t m_Binding = 0u;
        Container::VariableArray<RHI::TexturePtr> m_BoundTextures; ///< 束縛中のテクスチャの寿命を保つ。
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
