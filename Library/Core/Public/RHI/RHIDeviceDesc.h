#pragma once

#include "Container/String.h"
#include "DeviceCapabilities.h"
#include "Debug/DebugConfig.h"

#include <cstdint>

namespace NorvesLib::RHI
{

    /**
     * @brief グラフィックスAPIの選択を表す列挙型
     *
     * 本列挙はデバイス生成時のバックエンド選択用です。
     * IDevice::GetAPI() が返す実行時バックエンド報告用の RHI::API とは別物です。
     *
     * Default は実行時に Platform::GetDefaultGraphicsAPI() で解決されます。
     * 現時点では Windows 上の Default は Vulkan になります。
     */
    enum class GraphicsAPI
    {
        Default,  ///< プラットフォームデフォルトAPIを使用
        Vulkan,   ///< Vulkan（対応済み）
        D3D12,    ///< Direct3D 12（未実装）
        Null,     ///< ヌルバックエンド（テスト・ヘッドレス用、未実装）
    };

    /**
     * @brief RHIデバイス生成記述子
     *
     * RHIDeviceFactory::CreateRHIDevice() に渡してデバイスを生成します。
     * フィールドは実際に Vulkan バックエンドで使用可能なものだけを含みます。
     */
    struct RHIDeviceDesc
    {
        /**
         * @brief 使用するグラフィックスAPI
         * Default の場合は Platform::GetDefaultGraphicsAPI() で自動選択されます。
         */
        GraphicsAPI Api = GraphicsAPI::Default;

        /**
         * @brief RHI バリデーションレイヤーを有効にするか
         *
         * デフォルトは NORVES_BUILD_DEBUG に連動（Debug ビルドで true）。
         * リリースビルドでデバッグ検証が不要な場合は false に設定してください。
         * TODO: ビルド種別マクロ連動は将来的に BootConfig 経由で自動反映予定。
         */
#if NORVES_BUILD_DEBUG
        bool bEnableValidation = true;
#else
        bool bEnableValidation = false;
#endif

        /**
         * @brief 使う GPU の番号（物理デバイスの列挙の順。起動引数 --gpu=N）。負なら自動で選ぶ。
         *
         * 範囲の外や必須の条件を満たさない番号なら、警告して自動へ戻す。
         */
        int32_t PreferredDevice = -1;

        /**
         * @brief 統合 GPU・APU も候補にするか。
         *
         * true でも離散 GPU があれば離散を選ぶ。false なら離散 GPU だけを候補にする。
         */
        bool bAllowIntegrated = true;

        /** @brief キャッシュの保存先。空なら VkPipelineCache を作成せず、ディスクの入出力も行いません。 */
        Core::Container::String PipelineCachePath;

        /**
         * @brief GPU の能力の上書き
         *
         * 開発ビルドの起動引数（--force-no-rt、--force-no-neural、--force-no-mega-geometry、
         * --vram-budget-mib=N）と環境変数 NORVES_FORCE_NO_RT=1 から設定する。
         * Release ではこれらを読まないため、何も絞らない既定のままになる。
         */
        CapabilityOverrides Overrides;
    };

} // namespace NorvesLib::RHI
