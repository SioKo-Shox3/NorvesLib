#pragma once

#include "RHITypes.h"
#include "RHIDeviceDesc.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::RHI
{

    /**
     * @brief RHIデバイスファクトリ
     *
     * バックエンド固有ヘッダを include せず、抽象 DevicePtr を返します。
     * 呼び出し側は RHI::IDevice インターフェースのみを知れば十分です。
     *
     * @note 現時点で対応しているバックエンドは Vulkan のみです。
     *       D3D12 / Null バックエンドは今後のフェーズで追加予定。
     */

    /**
     * @brief RHIデバイスを生成して返す
     *
     * desc.Api が GraphicsAPI::Default の場合は
     * Platform::GetDefaultGraphicsAPI() でプラットフォーム既定APIに解決されます。
     * 対応していないAPIが要求された場合はエラーログを出力して nullptr を返します。
     *
     * @param desc デバイス生成記述子
     * @return 生成されたデバイスの共有ポインタ。失敗時は nullptr
     */
    DevicePtr CreateRHIDevice(const RHIDeviceDesc& desc);

    /**
     * @brief デバイスの作成に失敗したときの情報
     */
    struct RHIDeviceCreateFailure
    {
        /** @brief 必須の条件を満たす GPU が無かった（Vulkan に対応した GPU が 1 つも無い場合を含む） */
        bool bNoSuitableDevice = false;

        /** @brief 検出した GPU の名前（列挙の順） */
        Core::Container::VariableArray<Core::Container::String> DetectedDeviceNames;

        /** @brief 失敗の理由（ログ用） */
        Core::Container::String Reason;
    };

    /**
     * @brief RHIデバイスを生成して返す（失敗の情報つき）
     *
     * 1 引数版と同じくデバイスを作り、失敗したときは outFailure（nullptr 可）に理由を書く。
     *
     * @param desc デバイス生成記述子
     * @param outFailure 失敗の情報の書き先。nullptr なら書かない
     * @return 生成されたデバイスの共有ポインタ。失敗時は nullptr
     */
    DevicePtr CreateRHIDevice(const RHIDeviceDesc& desc, RHIDeviceCreateFailure* outFailure);

} // namespace NorvesLib::RHI
