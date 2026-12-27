// RT の影・RTGI・DDGI が共有する切り抜き用のテクスチャ表を定義する。
// インスタンスごとの切り抜き情報を作り、テクスチャ表を記述子セットへ束縛する。
#pragma once

#include "Rendering/FramePacket.h"
#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "RHI/DeviceCapabilities.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/ITexture.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    // AlphaClip.glsl の RAY_ALPHA_TEXTURE_CAPACITY と一致させる。印なしの容量は RHI の MaxDescriptorBindingArrayCount と同じ。
    inline constexpr uint32_t RayTracingAlphaTextureFallbackCapacity = 1024u;
    inline constexpr uint32_t RayTracingAlphaTextureUpdateAfterBindCapacity = 16384u;
    inline constexpr uint32_t RayTracingAlphaTextureSparseBit = 0x40000000u; // bit30 は sparse テクスチャの印。
    inline constexpr uint32_t RayTracingAlphaTextureIndexMask = 0x3FFFFFFFu;
    inline constexpr uint32_t RayTracingAlphaClipFlagEnabled = 1u;
    inline constexpr uint32_t RayTracingAlphaVertexMinimumStride = 32u; // 位置3・法線3・UV2。

    /// 1 つのパイプラインレイアウトに載る全セットを渡す。
    /// RHI と同じ規則で記述子を種類別に数え、レイアウト全体と各段の update-after-bind の上限を調べる。
    inline bool CanUseUpdateAfterBindTextureArray(const RHI::DeviceCapabilities& capabilities,
                                                 const Container::VariableArray<RHI::DescriptorSetDesc>& layoutSets)
    {
        const auto& limits = capabilities.DescriptorUpdateAfterBind;
        if (!limits.bSupported)
        {
            return false;
        }

        using RHI::ResourceBindType;
        using RHI::ShaderStage;
        struct StageCounts
        {
            ShaderStage Stage;
            uint64_t Samplers = 0u;
            uint64_t SampledImages = 0u;
            uint64_t Resources = 0u;
        };
        StageCounts stages[] = {
            {ShaderStage::Vertex}, {ShaderStage::Hull}, {ShaderStage::Domain}, {ShaderStage::Geometry},
            {ShaderStage::Pixel}, {ShaderStage::Compute}, {ShaderStage::RayGen}, {ShaderStage::Miss},
            {ShaderStage::ClosestHit}, {ShaderStage::AnyHit}, {ShaderStage::Intersection}, {ShaderStage::Callable}};

        uint64_t totalSamplers = 0u;
        uint64_t totalSampledImages = 0u;
        for (const auto& set : layoutSets)
        {
            for (const auto& binding : set.bindings)
            {
                const auto type = binding.type;
                const bool bCombined = type == ResourceBindType::CombinedImageSampler;
                if (binding.bUpdateAfterBind && !bCombined)
                {
                    return false;
                }

                const uint64_t samplers = (bCombined || type == ResourceBindType::Sampler) ? binding.count : 0u;
                const uint64_t sampledImages = (bCombined || type == ResourceBindType::Texture) ? binding.count : 0u;
                const uint64_t resources =
                    (type == ResourceBindType::Sampler || type == ResourceBindType::AccelerationStructure)
                        ? 0u : binding.count;
                totalSamplers += samplers;
                totalSampledImages += sampledImages;

                for (auto& counts : stages)
                {
                    if ((binding.stages & counts.Stage) == ShaderStage::None)
                    {
                        continue;
                    }
                    counts.Samplers += samplers;
                    counts.SampledImages += sampledImages;
                    counts.Resources += resources;
                }
            }
        }

        for (const auto& counts : stages)
        {
            if (counts.Samplers > limits.MaxPerStageSamplers ||
                counts.SampledImages > limits.MaxPerStageSampledImages ||
                counts.Resources > limits.MaxPerStageResources)
            {
                return false;
            }
        }
        return totalSamplers <= limits.MaxSetSamplers && totalSampledImages <= limits.MaxSetSampledImages;
    }

    /// 切り抜き用の配列をシェーダーの入口と同じ容量で定義する。
    inline RHI::DescriptorBinding MakeRayTracingAlphaTextureBinding(uint32_t binding, RHI::ShaderStage stages,
                                                                   bool bUpdateAfterBind)
    {
        const uint32_t count = bUpdateAfterBind ? RayTracingAlphaTextureUpdateAfterBindCapacity
                                                : RayTracingAlphaTextureFallbackCapacity;
        return {binding, RHI::ResourceBindType::CombinedImageSampler, stages, count, bUpdateAfterBind};
    }

    /// GPU の1インスタンス分の切り抜き情報。GLSL の uvec4 alphaClip と同じ並び。
    struct RayTracingAlphaClipGpuData
    {
        uint32_t Texture = 0u; // 表の番号と sparse の印。
        float Cutoff = 0.5f;
        float CoverageMultiplier = 1.0f;
        uint32_t Flags = 0u; // bit0 が立っていれば切り抜く。
    };
    static_assert(sizeof(RayTracingAlphaClipGpuData) == 16u);

    /// フレームごとの切り抜き用アルベドの表。Reset で配列の容量を指定し、0番に白のテクスチャを置く。
    class RayTracingAlphaTextureTable
    {
    public:
        void Reset(const RHI::TexturePtr& defaultWhiteTexture, uint32_t capacity = RayTracingAlphaTextureFallbackCapacity)
        {
            m_Capacity = capacity;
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

            if (m_Textures.size() >= m_Capacity)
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

        uint32_t GetCapacity() const
        {
            return m_Capacity;
        }

        bool HasOverflowed() const
        {
            return m_bOverflowed;
        }

    private:
        Container::VariableArray<RHI::TexturePtr> m_Textures;
        Container::UnorderedMap<const RHI::ITexture*, uint32_t> m_TextureIndices;
        uint32_t m_Capacity = RayTracingAlphaTextureFallbackCapacity;
        bool m_bOverflowed = false;
    };

    /// 記述子セットの配列 binding にテクスチャ表を束縛する。記述子セットごとに 1 つ持つ。
    /// 部分束縛では表にある要素だけを書き、通常は表の外を0番の白で埋める。
    /// セット・binding・サンプラー・容量・束縛方法が同じなら、変更のあった要素だけを書く。
    class RayTracingAlphaTextureBindings
    {
    public:
        bool Bind(const RHI::DescriptorSetPtr& descriptorSet, uint32_t binding,
                  const RayTracingAlphaTextureTable& table, const RHI::SamplerPtr& sampler,
                  uint32_t capacity, bool bPartiallyBound)
        {
            const auto& textures = table.GetTextures();
            if (!descriptorSet || !sampler || textures.empty() || !textures[0] || textures.size() > capacity)
            {
                Reset();
                return false;
            }

            const bool bWriteAll = m_DescriptorSet != descriptorSet ||
                                   m_Binding != binding ||
                                   m_Sampler != sampler ||
                                   m_Capacity != capacity ||
                                   m_bPartiallyBound != bPartiallyBound;
            const uint32_t writeCount = bPartiallyBound ? static_cast<uint32_t>(textures.size()) : capacity;
            // 部分束縛で表が縮んでも、書き換えていない要素の参照は保持する。
            if (bWriteAll || m_BoundTextures.size() < writeCount)
            {
                m_BoundTextures.resize(writeCount);
            }

            for (uint32_t index = 0u; index < writeCount; ++index)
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
            m_Capacity = capacity;
            m_bPartiallyBound = bPartiallyBound;
            return true;
        }

        /// 次の Bind で束縛対象の要素をすべて書き直す。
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
        uint32_t m_Capacity = 0u;
        bool m_bPartiallyBound = false;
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
