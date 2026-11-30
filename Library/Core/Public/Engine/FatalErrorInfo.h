#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    /// @brief エンジンの終了を要求した致命的エラーの種別。
    enum class FatalErrorKind : uint8_t
    {
        Unknown,
        GpuDeviceLost,
        GpuOutOfMemory,
        NoSuitableGpu
    };

    inline const char* ToString(FatalErrorKind kind) noexcept
    {
        switch (kind)
        {
        case FatalErrorKind::GpuDeviceLost:
            return "GpuDeviceLost";
        case FatalErrorKind::GpuOutOfMemory:
            return "GpuOutOfMemory";
        case FatalErrorKind::NoSuitableGpu:
            return "NoSuitableGpu";
        default:
            return "Unknown";
        }
    }

    /// @brief 最初の致命的エラーと発生時の GPU の情報。
    struct FatalErrorInfo
    {
        FatalErrorKind Kind = FatalErrorKind::Unknown;
        Container::String Message;
        Container::String LastGpuUploadAsset;
        Container::String GpuName;
        /// 検出した GPU の名前（列挙の順）。NoSuitableGpu のときだけ埋める。
        Container::VariableArray<Container::String> DetectedGpuNames;
    };
} // namespace NorvesLib::Core::Engine
