#include "RHI/RHIDeviceFactory.h"
#include "Platform/PlatformGraphics.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "Logging/LogMacros.h"
#include <exception>

namespace NorvesLib::RHI
{

    DevicePtr CreateRHIDevice(const RHIDeviceDesc& desc)
    {
        return CreateRHIDevice(desc, nullptr);
    }

    DevicePtr CreateRHIDevice(const RHIDeviceDesc& desc, RHIDeviceCreateFailure* outFailure)
    {
        if (outFailure)
        {
            *outFailure = RHIDeviceCreateFailure{};
        }

        // Default の場合はプラットフォームの既定APIへ解決する
        GraphicsAPI resolvedApi = desc.Api;
        if (resolvedApi == GraphicsAPI::Default)
        {
            resolvedApi = Core::Platform::GetDefaultGraphicsAPI();
        }

        switch (resolvedApi)
        {
        case GraphicsAPI::Vulkan:
        {
            LOG_INFO("CreateRHIDevice: Initializing Vulkan backend");
            try
            {
                Vulkan::VulkanInitParams params;
                params.bEnableValidation = desc.bEnableValidation;
                params.PreferredDevice = desc.PreferredDevice;
                params.bAllowIntegrated = desc.bAllowIntegrated;
                params.PipelineCachePath = desc.PipelineCachePath;
                params.Overrides = desc.Overrides;
                return Vulkan::VulkanDevice::Create(params);
            }
            catch (const Vulkan::NoSuitableDeviceError& e)
            {
                // 必須の条件を満たす GPU が無い。検出した GPU の名前を呼ぶ側の窓へ渡す。
                NORVES_LOG_ERROR("RHI", "CreateRHIDevice が Vulkan の初期化を中止しました。%s", e.what());
                if (outFailure)
                {
                    outFailure->bNoSuitableDevice = true;
                    outFailure->DetectedDeviceNames = e.GetDetectedDeviceNames();
                    outFailure->Reason = e.what();
                }
                return nullptr;
            }
            catch (const std::exception& e)
            {
                NORVES_LOG_ERROR("RHI", "CreateRHIDevice: Vulkan backend initialization failed: %s", e.what());
                if (outFailure)
                {
                    outFailure->Reason = e.what();
                }
                return nullptr;
            }
        }

        case GraphicsAPI::D3D12:
        {
            LOG_ERROR("CreateRHIDevice: D3D12 backend is not implemented");
            if (outFailure)
            {
                outFailure->Reason = "d3d12_not_implemented";
            }
            return nullptr;
        }

        case GraphicsAPI::Null:
        {
            LOG_ERROR("CreateRHIDevice: Null backend is not implemented");
            if (outFailure)
            {
                outFailure->Reason = "null_backend_not_implemented";
            }
            return nullptr;
        }

        default:
        {
            LOG_ERROR("CreateRHIDevice: Unknown graphics API");
            if (outFailure)
            {
                outFailure->Reason = "unknown_graphics_api";
            }
            return nullptr;
        }
        }
    }

} // namespace NorvesLib::RHI
