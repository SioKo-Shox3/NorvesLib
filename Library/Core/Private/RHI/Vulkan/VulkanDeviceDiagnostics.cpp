// デバイス喪失時に Vulkan の故障情報とキューごとのチェックポイントを一度だけ記録する。
#include "VulkanDevice.h"
#include "Diagnostics/GpuFaultSnapshot.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cstring>

namespace NorvesLib::RHI::Vulkan
{
    namespace
    {
        using Core::Diagnostics::GpuFaultInfoCapacity;
        using Core::Diagnostics::GpuFaultSnapshot;
        using Core::Diagnostics::GpuFaultVendorBinaryCapacity;

        const char* FaultAddressTypeName(VkDeviceFaultAddressTypeEXT type) noexcept
        {
            switch (type)
            {
            case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return "NONE";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "READ_INVALID";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "WRITE_INVALID";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "EXECUTE_INVALID";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "INSTRUCTION_POINTER_UNKNOWN";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "INSTRUCTION_POINTER_INVALID";
            case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "INSTRUCTION_POINTER_FAULT";
            default: return "UNKNOWN";
            }
        }

        const char* CheckpointStageName(VkPipelineStageFlagBits stage) noexcept
        {
            switch (stage)
            {
            case VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT: return "TOP_OF_PIPE";
            case VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT: return "DRAW_INDIRECT";
            case VK_PIPELINE_STAGE_VERTEX_INPUT_BIT: return "VERTEX_INPUT";
            case VK_PIPELINE_STAGE_VERTEX_SHADER_BIT: return "VERTEX_SHADER";
            case VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT: return "TESSELLATION_CONTROL_SHADER";
            case VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT: return "TESSELLATION_EVALUATION_SHADER";
            case VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT: return "GEOMETRY_SHADER";
            case VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT: return "FRAGMENT_SHADER";
            case VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT: return "EARLY_FRAGMENT_TESTS";
            case VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT: return "LATE_FRAGMENT_TESTS";
            case VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT: return "COLOR_ATTACHMENT_OUTPUT";
            case VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT: return "COMPUTE_SHADER";
            case VK_PIPELINE_STAGE_TRANSFER_BIT: return "TRANSFER";
            case VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT: return "BOTTOM_OF_PIPE";
            case VK_PIPELINE_STAGE_HOST_BIT: return "HOST";
            case VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT: return "ALL_GRAPHICS";
            case VK_PIPELINE_STAGE_ALL_COMMANDS_BIT: return "ALL_COMMANDS";
            case VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR: return "ACCELERATION_STRUCTURE_BUILD";
            case VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR: return "RAY_TRACING_SHADER";
            default: return "UNKNOWN";
            }
        }

        template <size_t Capacity>
        void CopyFaultText(char (&destination)[Capacity], const char* source) noexcept
        {
            size_t length = 0;
            while (length + 1 < Capacity && source[length] != '\0')
            {
                destination[length] = source[length];
                ++length;
            }
            destination[length] = '\0';
        }

        bool IsFaultInfoAvailable(VkResult result) noexcept
        {
            return result == VK_SUCCESS || result == VK_INCOMPLETE;
        }

        void CaptureFaultInfo(GpuFaultSnapshot& snapshot, VkDevice device,
                              const VkPhysicalDeviceFaultFeaturesEXT& features) noexcept
        {
            if (features.deviceFault != VK_TRUE)
            {
                snapshot.FaultStatus = "feature_unavailable";
                return;
            }

            const PFN_vkGetDeviceFaultInfoEXT getDeviceFaultInfo =
                VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceFaultInfoEXT;
            if (getDeviceFaultInfo == nullptr)
            {
                snapshot.FaultStatus = "function_unavailable";
                return;
            }

            VkDeviceFaultCountsEXT totals{};
            totals.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
            const VkResult countsResult = getDeviceFaultInfo(device, &totals, nullptr);
            if (!IsFaultInfoAvailable(countsResult))
            {
                snapshot.FaultStatus = "counts_failed";
                snapshot.FaultResult = static_cast<int32_t>(countsResult);
                return;
            }

            snapshot.AddressTotal = totals.addressInfoCount;
            snapshot.VendorTotal = totals.vendorInfoCount;
            snapshot.VendorBinaryTotalBytes = totals.vendorBinarySize;

            // BeginGpuFaultSnapshot が書き込みを許したスレッドだけが作業用の配列に触れる。
            static constinit VkDeviceFaultAddressInfoEXT addresses[GpuFaultInfoCapacity]{};
            static constinit VkDeviceFaultVendorInfoEXT vendors[GpuFaultInfoCapacity]{};
            const uint32_t addressCapacity = std::min(snapshot.AddressTotal, GpuFaultInfoCapacity);
            const uint32_t vendorCapacity = std::min(snapshot.VendorTotal, GpuFaultInfoCapacity);
            VkDeviceSize binaryCapacity = features.deviceFaultVendorBinary == VK_TRUE
                ? std::min<VkDeviceSize>(snapshot.VendorBinaryTotalBytes, GpuFaultVendorBinaryCapacity)
                : 0;

            VkDeviceFaultCountsEXT written{};
            VkDeviceFaultInfoEXT info{};
            const auto readDetails = [&]() noexcept
            {
                // 失敗時には件数も出力先も書き換わりうるため、再取得の前にすべて指定し直す。
                written = {VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT, nullptr,
                           addressCapacity, vendorCapacity, binaryCapacity};
                info = {VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, nullptr, {}, addresses, vendors,
                        binaryCapacity != 0 ? snapshot.VendorBinary : nullptr};
                return getDeviceFaultInfo(device, &written, &info);
            };

            VkResult detailsResult = readDetails();
            if (!IsFaultInfoAvailable(detailsResult) && binaryCapacity != 0)
            {
                binaryCapacity = 0;
                detailsResult = readDetails();
            }
            snapshot.FaultResult = static_cast<int32_t>(detailsResult);
            if (!IsFaultInfoAvailable(detailsResult))
            {
                snapshot.FaultStatus = "details_failed";
                return;
            }

            snapshot.FaultStatus = "captured";
            CopyFaultText(snapshot.Description, info.description);
            snapshot.VendorBinaryBytes = static_cast<uint32_t>(std::min(written.vendorBinarySize, binaryCapacity));
            snapshot.AddressCount = std::min(written.addressInfoCount, addressCapacity);
            for (uint32_t index = 0; index < snapshot.AddressCount; ++index)
            {
                const auto& address = addresses[index];
                snapshot.Addresses[index] = {FaultAddressTypeName(address.addressType),
                                             static_cast<int32_t>(address.addressType),
                                             address.reportedAddress, address.addressPrecision};
            }
            snapshot.VendorCount = std::min(written.vendorInfoCount, vendorCapacity);
            for (uint32_t index = 0; index < snapshot.VendorCount; ++index)
            {
                auto& vendor = snapshot.Vendors[index];
                CopyFaultText(vendor.Description, vendors[index].description);
                vendor.FaultCode = vendors[index].vendorFaultCode;
                vendor.FaultData = vendors[index].vendorFaultData;
            }
        }

        void CaptureQueueCheckpoints(GpuFaultSnapshot& snapshot, PFN_vkGetQueueCheckpointDataNV getCheckpoints,
                                     VkQueue queue, const char* queueName) noexcept
        {
            if (queue == VK_NULL_HANDLE)
            {
                return;
            }

            // 保存先が埋まっていても、別のキューの分を総数に含める。
            uint32_t total = 0;
            getCheckpoints(queue, &total, nullptr);
            snapshot.CheckpointTotal += total;
            const uint32_t capacity = std::min(total, GpuFaultInfoCapacity - snapshot.CheckpointCount);
            if (capacity == 0)
            {
                return;
            }

            static constinit VkCheckpointDataNV data[GpuFaultInfoCapacity]{};
            for (uint32_t index = 0; index < capacity; ++index)
            {
                data[index] = {VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV, nullptr, {}, nullptr};
            }
            uint32_t written = capacity;
            getCheckpoints(queue, &written, data);
            for (uint32_t index = 0; index < std::min(written, capacity); ++index)
            {
                auto& checkpoint = snapshot.Checkpoints[snapshot.CheckpointCount++];
                checkpoint.QueueName = queueName;
                checkpoint.StageName = CheckpointStageName(data[index].stage);
                checkpoint.Stage = static_cast<uint32_t>(data[index].stage);
                checkpoint.Marker = reinterpret_cast<uint64_t>(data[index].pCheckpointMarker);
            }
        }

        void CaptureCheckpoints(GpuFaultSnapshot& snapshot, const VulkanDevice& device) noexcept
        {
            if (!device.IsDiagnosticCheckpointsEnabled())
            {
                snapshot.CheckpointStatus = "extension_unavailable";
                return;
            }

            const auto getCheckpoints = reinterpret_cast<PFN_vkGetQueueCheckpointDataNV>(
                vkGetDeviceProcAddr(static_cast<VkDevice>(device.GetVkDevice()), "vkGetQueueCheckpointDataNV"));
            if (getCheckpoints == nullptr)
            {
                snapshot.CheckpointStatus = "function_unavailable";
                return;
            }

            const VkQueue graphics = static_cast<VkQueue>(device.GetGraphicsQueue());
            const VkQueue present = static_cast<VkQueue>(device.GetPresentQueue());
            CaptureQueueCheckpoints(snapshot, getCheckpoints, graphics, "graphics");
            if (present != graphics)
            {
                CaptureQueueCheckpoints(snapshot, getCheckpoints, present, "present");
            }
            snapshot.CheckpointStatus = snapshot.CheckpointCount == 0 ? "no_data" : "captured";
        }

#if NORVES_ENABLE_LOGGING
        void LogFaultSnapshot(const GpuFaultSnapshot& snapshot) noexcept
        try
        {
            if (std::strcmp(snapshot.FaultStatus, "feature_unavailable") == 0)
            {
                NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT unavailable feature_device_fault=0");
            }
            else if (std::strcmp(snapshot.FaultStatus, "function_unavailable") == 0)
            {
                NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT unavailable function_pointer=0");
            }
            else if (std::strcmp(snapshot.FaultStatus, "counts_failed") == 0)
            {
                NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT failed step=counts result=%d", snapshot.FaultResult);
            }
            else if (std::strcmp(snapshot.FaultStatus, "details_failed") == 0)
            {
                NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT failed step=details result=%d", snapshot.FaultResult);
            }
            else if (std::strcmp(snapshot.FaultStatus, "captured") == 0)
            {
                NORVES_LOG_ERROR(
                    "Vulkan",
                    "vkGetDeviceFaultInfoEXT captured result=%d total_addresses=%u written_addresses=%u total_vendors=%u written_vendors=%u total_vendor_binary_size=%llu written_vendor_binary_size=%llu description=%s",
                    snapshot.FaultResult, snapshot.AddressTotal, snapshot.AddressCount,
                    snapshot.VendorTotal, snapshot.VendorCount,
                    static_cast<unsigned long long>(snapshot.VendorBinaryTotalBytes),
                    static_cast<unsigned long long>(snapshot.VendorBinaryBytes), snapshot.Description);

                for (uint32_t index = 0; index < snapshot.AddressCount; ++index)
                {
                    const auto& address = snapshot.Addresses[index];
                    NORVES_LOG_ERROR(
                        "Vulkan",
                        "vkGetDeviceFaultInfoEXT address index=%u type=%d type_name=%s reported_address=%llu precision=%llu",
                        index, address.Type, address.TypeName,
                        static_cast<unsigned long long>(address.ReportedAddress),
                        static_cast<unsigned long long>(address.AddressPrecision));
                }

                for (uint32_t index = 0; index < snapshot.VendorCount; ++index)
                {
                    const auto& vendor = snapshot.Vendors[index];
                    NORVES_LOG_ERROR(
                        "Vulkan",
                        "vkGetDeviceFaultInfoEXT vendor index=%u description=%s code=%llu data=%llu",
                        index, vendor.Description,
                        static_cast<unsigned long long>(vendor.FaultCode),
                        static_cast<unsigned long long>(vendor.FaultData));
                }
            }

            for (uint32_t index = 0; index < snapshot.CheckpointCount; ++index)
            {
                const auto& checkpoint = snapshot.Checkpoints[index];
                NORVES_LOG_ERROR(
                    "Vulkan",
                    "vkGetQueueCheckpointDataNV checkpoint index=%u queue=%s stage=%s marker=%llu",
                    index, checkpoint.QueueName, checkpoint.StageName, static_cast<unsigned long long>(checkpoint.Marker));
            }
        }
        catch (...)
        {
            // 診断ログの失敗が待機や後始末に影響しないようにする。
        }
#endif
    }

    void VulkanDevice::CaptureDeviceFaultOnce(vk::Result result, const char* site, bool bInjected) noexcept
    {
        // 呼び出し側が m_sparseBindMutex を保持している場合があるため、採取中はロックを取らない。
        auto* snapshot = Core::Diagnostics::BeginGpuFaultSnapshot(
            "VK_ERROR_DEVICE_LOST", static_cast<int32_t>(result), site, bInjected);
        if (snapshot == nullptr)
        {
            return;
        }

        CopyFaultText(snapshot->Gpu.DeviceName, m_deviceProperties.deviceName.data());
        snapshot->Gpu.VendorId = m_deviceProperties.vendorID;
        snapshot->Gpu.DeviceId = m_deviceProperties.deviceID;
        snapshot->Gpu.DriverVersion = m_deviceProperties.driverVersion;
        snapshot->Gpu.ApiVersion = m_deviceProperties.apiVersion;

        if (bInjected)
        {
            // 注入ではデバイスが動作しているため、喪失後の診断情報は問い合わせない。
            snapshot->FaultStatus = "injected";
            snapshot->CheckpointStatus = "injected";
        }
        else
        {
            CaptureFaultInfo(*snapshot, static_cast<VkDevice>(m_device), m_deviceFaultFeatures);
            CaptureCheckpoints(*snapshot, *this);
        }

        Core::Diagnostics::CompleteGpuFaultSnapshot(*snapshot);
#if NORVES_ENABLE_LOGGING
        LogFaultSnapshot(*snapshot);
#endif
    }
} // namespace NorvesLib::RHI::Vulkan
