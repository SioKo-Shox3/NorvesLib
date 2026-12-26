#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    enum class WindowMode : uint8_t
    {
        Windowed,
        Borderless
    };

    enum class DisplayHdrMode : uint8_t
    {
        Off,
        Auto, ///< OS の HDR 設定に従う。
        On    ///< OS の設定にかかわらず HDR を要求する。
    };

    enum class DisplayHdrReason : uint8_t
    {
        None,
        SettingOff,
        ImGui,
        NoHdrSurface,
        OsHdrOff
    };

    /// 設定画面へ渡す HDR の状態と輝度。
    struct DisplayHdrStatus
    {
        bool bActive = false;
        bool bAvailable = false; ///< HDR の形式があり、ImGui を使っていないときに選択できる。
        DisplayHdrReason Reason = DisplayHdrReason::SettingOff; ///< HDR で表示するときは None。
        float PaperWhiteNits = 80.0f;
        float PeakNits = 1000.0f;
        float AutoPaperWhiteNits = 80.0f; ///< 表示方式や手動設定にかかわらず、HDR で白の明るさを自動にしたときの値。
    };

    inline constexpr size_t MonitorDeviceNameCapacity = 32; // 終端を含むバイト数
    inline constexpr int32_t DefaultClientWidth = 1280;
    inline constexpr int32_t DefaultClientHeight = 720;
    inline constexpr int32_t MinClientWidth = 64;
    inline constexpr int32_t MinClientHeight = 64;
    inline constexpr int32_t MaxClientWidth = 7680;
    inline constexpr int32_t MaxClientHeight = 4320;
    inline constexpr float MinRenderScale = 0.5f;
    inline constexpr float MaxRenderScale = 1.0f;
    inline constexpr float MinPaperWhiteNits = 80.0f;
    inline constexpr float MaxPaperWhiteNits = 500.0f;
    inline constexpr float MinPeakNits = 80.0f;
    inline constexpr float MaxPeakNits = 10000.0f;
    inline constexpr uint32_t MaxFrameRateLimit = 1000;
    inline constexpr uint32_t DefaultBackgroundFrameRateLimit = 30;
    inline constexpr uint32_t DefaultMinimizedWaitMilliseconds = 100;
    inline constexpr uint32_t MaxMinimizedWaitMilliseconds = 1000;

    namespace Detail
    {
        inline DisplayHdrMode SanitizeHdrMode(DisplayHdrMode mode)
        {
            return mode == DisplayHdrMode::Auto || mode == DisplayHdrMode::On ? mode : DisplayHdrMode::Off;
        }

        /// JSON の数値も float に変換する前に範囲に収める。0 は自動設定。
        inline float SanitizeNits(double value, float lower, float upper)
        {
            if (!std::isfinite(value) || value <= 0.0)
            {
                return 0.0f;
            }
            return value < lower ? lower : (value > upper ? upper : static_cast<float>(value));
        }

        inline float SanitizePaperWhiteNits(double value)
        {
            return SanitizeNits(value, MinPaperWhiteNits, MaxPaperWhiteNits);
        }

        inline float SanitizePeakNits(double value)
        {
            return SanitizeNits(value, MinPeakNits, MaxPeakNits);
        }
    }

    /// 仮想画面上の矩形（物理 px）。負の座標も取り、右端と下端は含まない。
    struct DisplayRect
    {
        int32_t Left = 0;
        int32_t Top = 0;
        int32_t Right = 0;
        int32_t Bottom = 0;

        constexpr int32_t GetWidth() const
        {
            return Right - Left;
        }

        constexpr int32_t GetHeight() const
        {
            return Bottom - Top;
        }
    };

    /// 外枠を含まないクライアント領域の大きさ（物理 px）。
    struct ClientSize
    {
        int32_t Width = 0;
        int32_t Height = 0;

        constexpr bool operator==(const ClientSize&) const = default;
    };

    /// ウィンドウ表示の解像度の候補に使う定型の寸法。幅・高さの昇順。
    inline constexpr ClientSize ResolutionPresets[] = {
        {960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440},
        {3200, 1800}, {3840, 2160}, {5120, 2880}, {7680, 4320}
    };

    struct MonitorInfo
    {
        DisplayRect MonitorRect;                           ///< モニター全体
        DisplayRect WorkRect;                              ///< タスクバーなどを除いた作業領域
        char DeviceName[MonitorDeviceNameCapacity] = {};   ///< ASCII のデバイス名（例は \\.\DISPLAY1）
        uint32_t Dpi = 96;                                 ///< モニターの DPI
        bool bPrimary = false;                             ///< 主モニターなら true
    };

    /// 窓の表示とフォーカスを失ったときの動作の設定。Engine::ApplyDisplaySettings で窓に反映する。
    struct DisplaySettings
    {
        /// 窓の表示方式。ボーダレスではモニター全体を使う。
        WindowMode Mode = WindowMode::Windowed;
        /// ウィンドウ表示時のクライアント領域の幅（物理 px）。
        int32_t ClientWidth = DefaultClientWidth;
        /// ウィンドウ表示時のクライアント領域の高さ（物理 px）。
        int32_t ClientHeight = DefaultClientHeight;
        /// 表示先のデバイス名（ASCII）。空なら主モニターを選ぶ。
        char MonitorDeviceName[MonitorDeviceNameCapacity] = {};
        /// 垂直同期を使うか。現在は値の保持のみ。
        bool bVSync = true;
        /// フレームレートの上限（fps）。0 は無制限。GameThread のフレームの終わりで次の予定の時刻まで待つ。
        uint32_t FrameRateLimit = 0;
        /// 出力に対する描画解像度の倍率（0.5～1.0）。現在は値の保持のみ。
        float RenderScale = 1.0f;
        /// フォーカスを失ったときにゲームを一時停止するか。
        bool bPauseOnFocusLoss = true;
        /// フォーカスを失ったときに消音するか。現在は値の保持のみ。
        bool bMuteOnFocusLoss = false;
        /// 窓が前面に無い（フォーカスが無い）ときの上限（fps）。0 は間引かない。
        /// FrameRateLimit も 0 でなければ小さい方を使う。30 は根拠のない仮の値。
        uint32_t BackgroundFrameRateLimit = DefaultBackgroundFrameRateLimit;
        /// 最小化の間に、描画を飛ばしてメッセージを待つ最長の時間（ミリ秒）。0 は待たない。100 は根拠のない仮の値。
        uint32_t MinimizedWaitMilliseconds = DefaultMinimizedWaitMilliseconds;

        /// 希望する HDR の表示方式。
        DisplayHdrMode HdrMode = DisplayHdrMode::Off;
        /// ペーパーホワイト（nit）。0 は OS の SDR の白の水準を使う。
        float PaperWhiteNits = 0.0f;
        /// ピーク輝度（nit）。0 はパネルのピークを使う。
        float PeakNits = 0.0f;

        void SetMonitorDeviceName(const char* name)
        {
            size_t i = 0;
            while (name && i < MonitorDeviceNameCapacity - 1 && name[i] != '\0')
            {
                MonitorDeviceName[i] = name[i];
                ++i;
            }
            MonitorDeviceName[i] = '\0';
        }

        bool HasMonitorDeviceName() const
        {
            return MonitorDeviceName[0] != '\0';
        }

        /// 値を有効範囲に収める。未知のデバイス名の判定は一覧を受け取る Detail::SanitizeDisplaySettings で行う。
        void Sanitize()
        {
            if (Mode != WindowMode::Windowed && Mode != WindowMode::Borderless)
            {
                Mode = WindowMode::Windowed;
            }
            if (ClientWidth <= 0 || ClientHeight <= 0)
            {
                ClientWidth = DefaultClientWidth;
                ClientHeight = DefaultClientHeight;
            }

            const auto clamp = [](auto value, auto lower, auto upper)
            {
                return value < lower ? lower : (value > upper ? upper : value);
            };
            ClientWidth = clamp(ClientWidth, MinClientWidth, MaxClientWidth);
            ClientHeight = clamp(ClientHeight, MinClientHeight, MaxClientHeight);
            MonitorDeviceName[MonitorDeviceNameCapacity - 1] = '\0';
            FrameRateLimit = clamp(FrameRateLimit, 0u, MaxFrameRateLimit);
            BackgroundFrameRateLimit = clamp(BackgroundFrameRateLimit, 0u, MaxFrameRateLimit);
            MinimizedWaitMilliseconds = clamp(MinimizedWaitMilliseconds, 0u, MaxMinimizedWaitMilliseconds);
            HdrMode = Detail::SanitizeHdrMode(HdrMode);
            PaperWhiteNits = Detail::SanitizePaperWhiteNits(PaperWhiteNits);
            PeakNits = Detail::SanitizePeakNits(PeakNits);
            RenderScale = std::isfinite(RenderScale) ? clamp(RenderScale, MinRenderScale, MaxRenderScale) : 1.0f;
        }
    };
} // namespace NorvesLib::Core::Engine
