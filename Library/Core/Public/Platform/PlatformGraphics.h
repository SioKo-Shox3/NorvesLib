#pragma once

#include "Platform/NativeWindowHandle.h"
#include "RHI/RHIDeviceDesc.h"

namespace NorvesLib::Core::Platform
{

    /**
     * @brief プラットフォームの既定グラフィックスAPIを返す
     *
     * フェーズ4方式に準拠した静的 Platform 関数です。
     * RHI::GraphicsAPI::Default が指定されたとき、このAPI解決関数を経由して
     * 実際のバックエンドに振り分けます。
     *
     * - Windows: RHI::GraphicsAPI::Vulkan を返します。
     *
     * @return プラットフォームデフォルトの GraphicsAPI 値
     */
    RHI::GraphicsAPI GetDefaultGraphicsAPI();

    /**
     * @brief 指定したグラフィックスAPIがサポートされているか確認する
     *
     * @param api 確認するAPI
     * @return 対応している場合 true
     * @note GraphicsAPI::Default は解決後の API を渡すこと（Default 自体は false を返す）
     */
    bool IsGraphicsAPISupported(RHI::GraphicsAPI api);

    /// 窓のあるモニターの表示情報。輝度は nit 単位で、0 は不明を表す。
    struct DisplayHdrInfo
    {
        bool bValid = false;                    ///< 出力情報を取得できたか。false なら他の値は使わない。
        bool bHdrEnabled = false;               ///< OS で HDR が有効か。
        float MaxLuminanceNits = 0.0f;          ///< パネルのピーク輝度。
        float MaxFullFrameLuminanceNits = 0.0f; ///< 画面全体での最大輝度。
        float SdrWhiteNits = 0.0f;              ///< OS が SDR の白に割り当てる輝度。
    };

    /// 窓の表示先を照会する。SDR の白だけが不明な場合も出力情報は有効。
    DisplayHdrInfo QueryDisplayHdrInfo(const NativeWindowHandle& window) noexcept;

} // namespace NorvesLib::Core::Platform
