#pragma once

#include <cstdint>
#include <stdexcept>

namespace NorvesLib::RHI
{
    /// @brief GPU デバイスや描画サーフェスの喪失、デバイスメモリの不足を区別する。
    enum class DeviceLostKind : uint8_t
    {
        DeviceLost,
        SurfaceLost,
        OutOfDeviceMemory
    };

    inline const char* ToString(DeviceLostKind kind) noexcept
    {
        switch (kind)
        {
        case DeviceLostKind::DeviceLost:
            return "DeviceLost";
        case DeviceLostKind::SurfaceLost:
            return "SurfaceLost";
        case DeviceLostKind::OutOfDeviceMemory:
            return "OutOfDeviceMemory";
        }
        return "Unknown";
    }

    /// @brief RHI の致命的なエラーとその種別を伝える。
    class DeviceLostError : public std::runtime_error
    {
    public:
        DeviceLostError(DeviceLostKind kind, const char* message)
            : std::runtime_error(message), m_kind(kind)
        {
        }

        DeviceLostKind GetKind() const noexcept { return m_kind; }

    private:
        DeviceLostKind m_kind;
    };
}
