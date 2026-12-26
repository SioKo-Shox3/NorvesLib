#include "Platform/PlatformGraphics.h"

#if defined(_WIN32)
#include "Container/VariableArray.h"
#include <cmath>
#include <Windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

namespace NorvesLib::Core::Platform
{

    RHI::GraphicsAPI GetDefaultGraphicsAPI()
    {
        // Windows プラットフォームの既定バックエンドは Vulkan
        return RHI::GraphicsAPI::Vulkan;
    }

    bool IsGraphicsAPISupported(RHI::GraphicsAPI api)
    {
        // 現時点で Windows が対応しているバックエンドは Vulkan のみ
        return api == RHI::GraphicsAPI::Vulkan;
    }

#if defined(_WIN32)
    namespace
    {
        float ValidLuminance(float nits)
        {
            return std::isfinite(nits) && nits > 0.0f ? nits : 0.0f;
        }

        bool QueryOutputDesc(HMONITOR monitor, DXGI_OUTPUT_DESC1& desc)
        {
            using Microsoft::WRL::ComPtr;

            // OS で HDR を切り替えた後の状態を取得するため、毎回ファクトリーを作る。
            ComPtr<IDXGIFactory1> factory;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))))
            {
                return false;
            }

            for (UINT adapterIndex = 0; ; ++adapterIndex)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (FAILED(factory->EnumAdapters1(adapterIndex, adapter.GetAddressOf())))
                {
                    return false;
                }

                for (UINT outputIndex = 0; ; ++outputIndex)
                {
                    ComPtr<IDXGIOutput> output;
                    if (FAILED(adapter->EnumOutputs(outputIndex, output.GetAddressOf())))
                    {
                        break;
                    }

                    ComPtr<IDXGIOutput6> output6;
                    if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc)) &&
                        desc.Monitor == monitor)
                    {
                        return true;
                    }
                }
            }
        }

        float QuerySdrWhiteNits(HMONITOR monitor)
        {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(monitor, &info))
            {
                return 0.0f;
            }

            Container::VariableArray<DISPLAYCONFIG_PATH_INFO> paths;
            Container::VariableArray<DISPLAYCONFIG_MODE_INFO> modes;
            constexpr int kMaxAttempts = 3;
            for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
            {
                UINT32 pathCount = 0;
                UINT32 modeCount = 0;
                if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS ||
                    pathCount == 0 || modeCount == 0)
                {
                    return 0.0f;
                }

                paths.resize(pathCount);
                modes.resize(modeCount);
                const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                                                       &modeCount, modes.data(), nullptr);
                if (result == ERROR_INSUFFICIENT_BUFFER)
                {
                    // サイズの照会後に表示構成が変わった場合は、必要なサイズを取り直す。
                    continue;
                }
                if (result != ERROR_SUCCESS)
                {
                    return 0.0f;
                }

                for (UINT32 index = 0; index < pathCount; ++index)
                {
                    const auto& path = paths[index];
                    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                    source.header.size = sizeof(source);
                    source.header.adapterId = path.sourceInfo.adapterId;
                    source.header.id = path.sourceInfo.id;
                    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                        lstrcmpiW(source.viewGdiDeviceName, info.szDevice) != 0)
                    {
                        continue;
                    }

                    // デバイス名は経路の入力側、SDR の白は同じ経路の出力側から取得する。
                    DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
                    white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
                    white.header.size = sizeof(white);
                    white.header.adapterId = path.targetInfo.adapterId;
                    white.header.id = path.targetInfo.id;
                    if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS)
                    {
                        return static_cast<float>(white.SDRWhiteLevel) * 80.0f / 1000.0f;
                    }
                }
                break;
            }
            return 0.0f;
        }
    } // namespace
#endif

    DisplayHdrInfo QueryDisplayHdrInfo(const NativeWindowHandle& window) noexcept
    {
#if defined(_WIN32)
        const HWND hwnd = static_cast<HWND>(window.Handle1);
        if (window.WindowType != NativeWindowHandle::Type::Win32 || !IsWindow(hwnd))
        {
            return {};
        }

        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        DXGI_OUTPUT_DESC1 desc{};
        if (!monitor || !QueryOutputDesc(monitor, desc))
        {
            return {};
        }

        DisplayHdrInfo info;
        info.bValid = true;
        info.bHdrEnabled = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        info.MaxLuminanceNits = ValidLuminance(desc.MaxLuminance);
        info.MaxFullFrameLuminanceNits = ValidLuminance(desc.MaxFullFrameLuminance);
        try
        {
            info.SdrWhiteNits = QuerySdrWhiteNits(monitor);
        }
        catch (...)
        {
            // 経路のメモリを確保できなくても、DXGI で取得した情報は使える。
            info.SdrWhiteNits = 0.0f;
        }
        return info;
#else
        (void)window;
        return {};
#endif
    }

} // namespace NorvesLib::Core::Platform
