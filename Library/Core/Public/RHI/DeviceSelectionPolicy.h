#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::RHI
{

    /**
     * @brief 物理デバイスの種別
     *
     * Vulkan の VkPhysicalDeviceType に対応するが、Vulkan の型には依らない。
     */
    enum class PhysicalDeviceKind : uint8_t
    {
        Discrete,   ///< 離散 GPU
        Integrated, ///< 統合 GPU・APU
        Virtual,    ///< 仮想 GPU
        Cpu,        ///< CPU で動く実装
        Other,      ///< それ以外
    };

    /**
     * @brief 選定の候補 1 つ
     *
     * バックエンド（Vulkan）が物理デバイスから埋める。選定の関数はこの値だけを見る。
     */
    struct PhysicalDeviceCandidate
    {
        /** @brief デバイスの名前 */
        Core::Container::String Name;

        /** @brief 種別 */
        PhysicalDeviceKind Kind = PhysicalDeviceKind::Other;

        /** @brief DEVICE_LOCAL のヒープの大きさの合計（バイト） */
        uint64_t DeviceLocalHeapBytes = 0;

        /** @brief API の版。Vulkan と同じ詰め方（variant<<29 | major<<22 | minor<<12 | patch） */
        uint32_t ApiVersion = 0;

        /** @brief ベンダーの番号 */
        uint32_t VendorId = 0;

        /** @brief ドライバの版の生の値（表示の詰め方はバックエンドが決める） */
        uint32_t DriverVersion = 0;

        /** @brief レイクエリか RT パイプラインを使える（ResolveRayTracingCapabilities で判定） */
        bool bRayTracing = false;

        /** @brief グラフィックスとコンピュートのキューがある */
        bool bHasRequiredQueues = false;

        /** @brief VK_KHR_swapchain がある */
        bool bHasSwapchain = false;

        /** @brief samplerAnisotropy の機能がある */
        bool bSamplerAnisotropy = false;

        /** @brief fillModeNonSolid の機能がある */
        bool bFillModeNonSolid = false;
    };

    /**
     * @brief 選定の条件
     */
    struct DeviceSelectionCriteria
    {
        /** @brief 使う候補の番号（列挙の順）。負なら自動で選ぶ */
        int32_t PreferredDevice = -1;

        /** @brief false なら離散 GPU だけを候補にする（以前の判定と同じ） */
        bool bAllowIntegrated = true;

        /** @brief 求める API の版の major */
        uint32_t MinApiMajor = 1;

        /** @brief 求める API の版の minor */
        uint32_t MinApiMinor = 2;
    };

    /**
     * @brief 選定の結果
     */
    struct DeviceSelectionResult
    {
        /** @brief 選んだ候補の番号。適合する候補が無ければ -1 */
        int32_t SelectedIndex = -1;

        /** @brief 選んだ理由（または全部を落とした理由）。機械が照合する英語の札 */
        Core::Container::String Reason;

        /**
         * @brief 候補ごとの理由（候補と同じ長さ。候補が 0 個なら空）
         *
         * 選んだ候補は空の文字列。条件を満たしたが選ばれなかった候補は、自動選定なら
         * `lower_rank`、明示指定で選んだ場合は `not_preferred`。必須の条件を欠いた候補は欠けたものの札を `,` でつなぐ。
         */
        Core::Container::VariableArray<Core::Container::String> RejectReasons;

        /** @brief PreferredDevice が候補の数以上だった（自動へ戻した） */
        bool bPreferredOutOfRange = false;

        /** @brief PreferredDevice の候補が必須の条件を満たさなかった（自動へ戻した） */
        bool bPreferredRejected = false;
    };

    namespace Detail
    {
        /**
         * @brief 物理デバイスの候補から使う 1 つを選ぶ
         *
         * 必須の条件（必要なキュー・swapchain・samplerAnisotropy・fillModeNonSolid・API の版）を満たす候補から、
         * 種別（離散 > 統合 > その他）→ DEVICE_LOCAL のヒープの大きさ → RT の有無 → 番号の小ささ、の順で選ぶ。
         * PreferredDevice が範囲の中で条件を満たせばそれを選び、そうでなければ自動へ戻す。
         * 例外を投げず、ログを出さず、グローバルな状態を持たない。
         *
         * @param candidates 候補の列（列挙の順）
         * @param criteria 選定の条件
         * @return 選んだ番号と理由
         */
        DeviceSelectionResult SelectPhysicalDevice(
            const Core::Container::VariableArray<PhysicalDeviceCandidate>& candidates,
            const DeviceSelectionCriteria& criteria);

        /**
         * @brief 種別をログ用の英語の札にする
         * @return "discrete" / "integrated" / "virtual" / "cpu" / "other"
         */
        const char* ToString(PhysicalDeviceKind kind) noexcept;
    } // namespace Detail

} // namespace NorvesLib::RHI
