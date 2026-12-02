#pragma once

#include "VulkanDevice.h"
#include "VulkanBuffer.h"

namespace NorvesLib::RHI::Vulkan
{
    class VulkanCommandList;
    class VulkanDescriptorSet;

    /**
     * @brief Vulkan加速構造とその構築領域を管理する
     */
    class VulkanAccelerationStructure final : public IAccelerationStructure
    {
    public:
        VulkanAccelerationStructure(
            TSharedPtr<VulkanDevice> device,
            const AccelerationStructureDesc& desc);
        ~VulkanAccelerationStructure() override;

        const AccelerationStructureDesc& GetDesc() const override { return m_desc; }
        uint64_t GetSize() const override { return m_size; }
        uint64_t GetDeviceAddress() const override { return m_deviceAddress; }
        bool Build(const AccelerationStructureBuildDesc& desc) override;

        vk::AccelerationStructureKHR GetVkAccelerationStructure() const { return m_accelerationStructure; }

        /** @brief BLAS の幾何 1 つの、構築したときの形（Update できるかの判定に使う） */
        struct BuiltGeometryShape
        {
            vk::GeometryTypeKHR geometryType = vk::GeometryTypeKHR::eTriangles;
            vk::GeometryFlagsKHR flags{};
            vk::Format vertexFormat = vk::Format::eUndefined;
            vk::IndexType indexType = vk::IndexType::eNoneKHR;
            uint32_t maxVertex = 0;
            uint32_t primitiveCount = 0;

            bool operator==(const BuiltGeometryShape& other) const
            {
                return geometryType == other.geometryType && flags == other.flags &&
                       vertexFormat == other.vertexFormat && indexType == other.indexType &&
                       maxVertex == other.maxVertex && primitiveCount == other.primitiveCount;
            }
        };

        /**
         * @brief BLAS の構築の記述を Vulkan の幾何・範囲・形へ変える（同期の Build と記録で共用する）
         * @param desc 構築の記述（BottomLevel）
         * @param outGeometries 幾何（先に空にしてから詰める）
         * @param outRanges 幾何ごとの範囲（先に空にしてから詰める）
         * @param outShapes 幾何ごとの形（先に空にしてから詰める）
         * @param outInputBuffers null でなければ、入力に使った頂点・インデックス・AABB のバッファを足す（記録の寿命の保持に使う）
         * @return 入力が不正（別のデバイスのバッファなど）なら false
         */
        bool MakeBottomLevelGeometries(const AccelerationStructureBuildDesc& desc,
                                       VariableArray<vk::AccelerationStructureGeometryKHR>& outGeometries,
                                       VariableArray<vk::AccelerationStructureBuildRangeInfoKHR>& outRanges,
                                       VariableArray<BuiltGeometryShape>& outShapes,
                                       VariableArray<TSharedPtr<VulkanBuffer>>* outInputBuffers) const;

    private:
        friend class VulkanCommandList;
        friend class VulkanDescriptorSet;

        TSharedPtr<VulkanDevice> m_device;
        AccelerationStructureDesc m_desc;
        TSharedPtr<VulkanBuffer> m_storageBuffer;
        vk::AccelerationStructureKHR m_accelerationStructure;
        uint64_t m_size = 0;
        uint64_t m_buildScratchSize = 0;
        uint64_t m_deviceAddress = 0;
        // 直近Buildで使用した実instance数
        uint32_t m_lastBuiltInstanceCount = 0;
        // 直近の構築（BLAS）の幾何ごとの形。空なら構築の履歴なし
        VariableArray<BuiltGeometryShape> m_lastBuiltGeometryShapes;
    };
} // namespace NorvesLib::RHI::Vulkan
