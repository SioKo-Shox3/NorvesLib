#pragma once

#include "Engine/DisplaySettings.h"
#include "Container/VariableArray.h"
#include "RHI/PresentationSurfaceSelection.h"

#include <algorithm>

namespace NorvesLib::Core::Engine::Detail
{
    struct HdrPresentationDecision
    {
        RHI::HdrMode Mode;
        DisplayHdrReason Reason;
    };

    inline DisplayHdrReason GetHdrRequestBlockReason(bool bOsHdrEnabled, DisplayHdrMode mode, bool bImGui)
    {
        if (bImGui)
        {
            return DisplayHdrReason::ImGui;
        }
        switch (mode)
        {
        case DisplayHdrMode::On:
            return DisplayHdrReason::None;
        case DisplayHdrMode::Auto:
            return bOsHdrEnabled ? DisplayHdrReason::None : DisplayHdrReason::OsHdrOff;
        default:
            return DisplayHdrReason::SettingOff;
        }
    }

    inline bool WantsHdrPresentation(bool bOsHdrEnabled, DisplayHdrMode mode, bool bImGui)
    {
        return GetHdrRequestBlockReason(bOsHdrEnabled, mode, bImGui) == DisplayHdrReason::None;
    }

    /// 色空間と伝達関数の検査も含め、スワップチェーンと同じ優先順で選ぶ。
    inline RHI::HdrMode ChooseHdrPresentationMode(const RHI::PresentationSurfaceCandidate* candidates,
                                                  uint32_t candidateCount)
    {
        const uint32_t index = RHI::Detail::ChoosePresentationSurface(candidates, candidateCount, RHI::HdrMode::Auto);
        if (index == RHI::kNoPresentationSurface)
        {
            return RHI::HdrMode::Off;
        }
        switch (candidates[index].SurfaceFormat)
        {
        case RHI::Format::R16G16B16A16_FLOAT:
            return RHI::HdrMode::ScRGB;
        case RHI::Format::R10G10B10A2_UNORM:
            return RHI::HdrMode::HDR10;
        default:
            return RHI::HdrMode::Off;
        }
    }

    inline bool HasHdrPresentationSurface(const RHI::PresentationSurfaceCandidate* candidates, uint32_t count)
    {
        return ChooseHdrPresentationMode(candidates, count) != RHI::HdrMode::Off;
    }

    inline HdrPresentationDecision DecideHdrPresentation(bool bOsHdrEnabled,
        const RHI::PresentationSurfaceCandidate* candidates, uint32_t candidateCount, DisplayHdrMode mode, bool bImGui)
    {
        const auto reason = GetHdrRequestBlockReason(bOsHdrEnabled, mode, bImGui);
        if (reason != DisplayHdrReason::None)
        {
            return {RHI::HdrMode::Off, reason};
        }
        const auto selected = ChooseHdrPresentationMode(candidates, candidateCount);
        return {selected, selected == RHI::HdrMode::Off ? DisplayHdrReason::NoHdrSurface : DisplayHdrReason::None};
    }

    inline float ResolveNits(float setting, float reported, float fallback)
    {
        const float value = std::isfinite(setting) && setting > 0.0f ? setting : reported;
        return std::isfinite(value) && value > 0.0f ? std::min(value, MaxPeakNits) : fallback;
    }

    inline float ResolvePaperWhiteNits(float setting, float osSdrWhiteNits)
    {
        // OS の白には手動設定の範囲を適用しない。
        return ResolveNits(setting, osSdrWhiteNits, 80.0f);
    }

    inline float ResolvePeakNits(float setting, float panelPeakNits, float paperWhiteNits)
    {
        const float peak = ResolveNits(setting, panelPeakNits, RHI::kDefaultPresentationPeakNits);
        return std::min(std::max(peak, paperWhiteNits), MaxPeakNits);
    }

    inline bool IsSameMonitorDeviceName(const char* a, const char* b)
    {
        const auto toLower = [](char c)
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        };
        a = a ? a : "";
        b = b ? b : "";
        while (*a && toLower(*a) == toLower(*b))
        {
            ++a;
            ++b;
        }
        return *a == *b;
    }

    inline int32_t FindPrimaryMonitorIndex(const MonitorInfo* monitors, size_t count)
    {
        if (!monitors || count == 0)
        {
            return -1;
        }

        int32_t originIndex = -1;
        for (size_t i = 0; i < count; ++i)
        {
            if (monitors[i].bPrimary)
            {
                return static_cast<int32_t>(i);
            }
            const DisplayRect& rect = monitors[i].MonitorRect;
            if (originIndex < 0 && rect.Left <= 0 && rect.Top <= 0 && rect.Right > 0 && rect.Bottom > 0)
            {
                originIndex = static_cast<int32_t>(i);
            }
        }
        return originIndex >= 0 ? originIndex : 0;
    }

    /// 空の指定は一覧から主モニターのデバイス名に直す。一覧がなければ指定をそのまま返す。
    inline const char* ResolveMonitorDeviceName(const MonitorInfo* monitors, size_t count, const char* deviceName)
    {
        if (deviceName && *deviceName)
        {
            return deviceName;
        }
        const int32_t index = FindPrimaryMonitorIndex(monitors, count);
        return index >= 0 ? monitors[index].DeviceName : deviceName;
    }

    inline int32_t FindMonitorIndexByName(const MonitorInfo* monitors, size_t count, const char* deviceName)
    {
        if (!monitors || !deviceName || !*deviceName)
        {
            return -1;
        }
        for (size_t i = 0; i < count; ++i)
        {
            if (IsSameMonitorDeviceName(monitors[i].DeviceName, deviceName))
            {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    inline int32_t ResolveMonitorIndex(const MonitorInfo* monitors, size_t count, const char* deviceName)
    {
        const int32_t index = FindMonitorIndexByName(monitors, count, deviceName);
        return index >= 0 ? index : FindPrimaryMonitorIndex(monitors, count);
    }

    inline void SanitizeDisplaySettings(DisplaySettings& settings, const MonitorInfo* monitors, size_t count)
    {
        settings.Sanitize();
        // 一覧が取得できないときは、保存してある表示先を残す。
        if (monitors && count > 0 && settings.HasMonitorDeviceName() &&
            FindMonitorIndexByName(monitors, count, settings.MonitorDeviceName) < 0)
        {
            settings.SetMonitorDeviceName(nullptr);
        }
    }

    inline DisplayRect ComputeBorderlessRect(const MonitorInfo& monitor)
    {
        return monitor.MonitorRect;
    }

    inline float DpiToScale(uint32_t dpi)
    {
        return dpi == 0 ? 1.0f : static_cast<float>(dpi) / 96.0f;
    }

    inline int32_t ScaleForDpi(int32_t value, uint32_t fromDpi, uint32_t toDpi)
    {
        const int64_t divisor = fromDpi == 0 ? 96 : fromDpi;
        const int64_t product = static_cast<int64_t>(value) * (toDpi == 0 ? 96 : toDpi);
        // MulDiv と同じく、端数がちょうど半分なら負の値も 0 から遠い方へ丸める。
        const int64_t rounded = (product + (product < 0 ? -divisor / 2 : divisor / 2)) / divisor;
        return static_cast<int32_t>(std::clamp<int64_t>(rounded, INT32_MIN, INT32_MAX));
    }

    inline ClientSize FitClientSizeToWorkArea(ClientSize requested, const DisplayRect& work,
                                              int32_t frameWidth, int32_t frameHeight)
    {
        const int32_t maxWidth = std::clamp(work.GetWidth() - frameWidth, MinClientWidth, MaxClientWidth);
        const int32_t maxHeight = std::clamp(work.GetHeight() - frameHeight, MinClientHeight, MaxClientHeight);
        return {std::clamp(requested.Width, MinClientWidth, maxWidth),
                std::clamp(requested.Height, MinClientHeight, maxHeight)};
    }

    /// 外枠を含む窓が収まらないときは、作業領域の左上にそろえる。
    inline DisplayRect CenterRectInWorkArea(const DisplayRect& work, int32_t windowWidth, int32_t windowHeight)
    {
        int32_t left = work.Left;
        int32_t top = work.Top;
        if (windowWidth <= work.GetWidth() && windowHeight <= work.GetHeight())
        {
            left += (work.GetWidth() - windowWidth) / 2;
            top += (work.GetHeight() - windowHeight) / 2;
        }
        return {left, top, left + windowWidth, top + windowHeight};
    }

    inline Container::VariableArray<ClientSize> BuildResolutionCandidates(
        WindowMode mode, const MonitorInfo& monitor, int32_t frameWidth, int32_t frameHeight, ClientSize current)
    {
        if (mode == WindowMode::Borderless)
        {
            return {{monitor.MonitorRect.GetWidth(), monitor.MonitorRect.GetHeight()}};
        }

        Container::VariableArray<ClientSize> candidates;
        for (const ClientSize size : ResolutionPresets)
        {
            if (FitClientSizeToWorkArea(size, monitor.WorkRect, frameWidth, frameHeight) == size)
            {
                candidates.push_back(size);
            }
        }

        // 作業領域に収めた既定の寸法と現在の寸法を、定型の解像度と同じ昇順で差し込む。
        const auto insertFitted = [&](ClientSize size)
        {
            size = FitClientSizeToWorkArea(size, monitor.WorkRect, frameWidth, frameHeight);
            const auto position = std::lower_bound(candidates.begin(), candidates.end(), size,
                [](ClientSize a, ClientSize b)
                {
                    return a.Width == b.Width ? a.Height < b.Height : a.Width < b.Width;
                });
            if (position == candidates.end() || *position != size)
            {
                candidates.insert(position, size);
            }
        };
        insertFitted({DefaultClientWidth, DefaultClientHeight});
        insertFitted(current);
        return candidates;
    }
} // namespace NorvesLib::Core::Engine::Detail
