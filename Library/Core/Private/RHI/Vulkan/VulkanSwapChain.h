#pragma once

#include "RHI/ISwapChain.h"
#include "RHI/IDevice.h"
#include "RHI/PresentationSurfaceSelection.h"
#include "Thread/Atomic.h"

// Windowsプラットフォーム用Vulkan拡張
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#define NOMINMAX
#endif

#define VULKAN_HPP_NO_CONSTRUCTORS
#include <vulkan/vulkan.hpp>
#include "Container/Containers.h"

namespace NorvesLib::RHI::Vulkan
{
    // 明示的なusing宣言（グローバル名前空間から参照）
    using ::NorvesLib::Core::Container::MakeShared;
    using ::NorvesLib::Core::Container::TSharedPtr;
    using ::NorvesLib::Core::Container::TWeakPtr;
    using ::NorvesLib::Core::Container::VariableArray;

    class VulkanDevice;
    class VulkanTexture;

    namespace Detail
    {
        inline bool IsAcquireStateReady(uint32_t width,
                                        uint32_t height,
                                        bool bHasSwapChain,
                                        bool bHasFrameSync)
        {
            return width > 0 && height > 0 && bHasSwapChain && bHasFrameSync;
        }

        inline SwapChainBeginFrameStatus ClassifyFenceWaitResult(vk::Result result)
        {
            return result == vk::Result::eSuccess
                       ? SwapChainBeginFrameStatus::Success
                       : SwapChainBeginFrameStatus::Fatal;
        }

        inline SwapChainBeginFrameStatus ClassifyAcquireResult(vk::Result result)
        {
            switch (result)
            {
            case vk::Result::eSuccess:
            case vk::Result::eSuboptimalKHR:
                return SwapChainBeginFrameStatus::Success;
            case vk::Result::eErrorOutOfDateKHR:
                return SwapChainBeginFrameStatus::OutOfDate;
            case vk::Result::eNotReady:
            case vk::Result::eTimeout:
                return SwapChainBeginFrameStatus::NotReady;
            default:
                return SwapChainBeginFrameStatus::Fatal;
            }
        }
    } // namespace Detail

    /**
     * @brief Vulkanスワップチェーン実装クラス
     */
    class VulkanSwapChain : public ISwapChain
    {
    public:
        /**
         * @brief コンストラクタ
         * @param device Vulkanデバイス
         * @param desc スワップチェーン作成情報
         * @param bSwapchainColorSpaceExtension HDR の色空間を選択できる拡張が有効か
         * @param pfnSetHdrMetadata HDR メタデータを設定する関数。利用できない場合は nullptr
         */
        VulkanSwapChain(TSharedPtr<VulkanDevice> device, const SwapChainDesc &desc,
                        bool bSwapchainColorSpaceExtension = false, PFN_vkSetHdrMetadataEXT pfnSetHdrMetadata = nullptr);

        /**
         * @brief デストラクタ
         */
        ~VulkanSwapChain() override;

        /**
         * @brief 次のバックバッファのインデックスを取得
         * @return バックバッファのインデックス
         */
        uint32_t GetCurrentBackBufferIndex() const override;

        /**
         * @brief バックバッファの数を取得
         * @return バックバッファの数
         */
        uint32_t GetBufferCount() const override { return static_cast<uint32_t>(m_swapChainImages.size()); }

        /**
         * @brief バックバッファのテクスチャを取得
         * @param index バックバッファのインデックス
         * @return テクスチャへのポインタ
         */
        TexturePtr GetBackBuffer(uint32_t index) const override;

        /**
         * @brief 現在のバックバッファテクスチャを取得
         * @return 現在のバックバッファテクスチャ
         */
        TexturePtr GetCurrentBackBuffer() const override;

        /**
         * @brief スワップチェーンをリサイズ
         * @param width 新しい幅
         * @param height 新しい高さ
         */
        void Resize(uint32_t width, uint32_t height) override;

        /**
         * @brief VSync の設定が変わったときにスワップチェーンを作り直す。
         * 最小化中は保留し、復帰後の最初の BeginFrame の作り直しで反映する。
         * @param bEnabled 垂直同期を有効にする場合は true
         */
        void SetVSync(bool bEnabled) override;
        void ApplyDisplaySettings(const SwapChainDisplaySettings& settings) override;

        /**
         * @brief フレーム開始（フェンス待機＋イメージ取得）
         * @return image acquire の構造化結果
         */
        SwapChainBeginFrameStatus BeginFrame() override;

        /**
         * @brief フレーム終了（セマフォ同期付きサブミット＋プレゼント）
         * @param commandList 実行するコマンドリスト
         */
        SwapChainEndFrameResult EndFrame(CommandListPtr commandList) override;
        /**
         * @brief フレーム終了（複数のコマンドリストを 1 回でサブミット＋プレゼント）
         * @param commandLists 提出するリストの並び（並びの順に実行する）
         * @param commandListCount 並びの数
         */
        SwapChainEndFrameResult EndFrame(const CommandListPtr *commandLists, uint32_t commandListCount) override;
        SwapChainBeginFrameStatus BeginOffscreenFrame() override;
        SwapChainEndFrameResult EndOffscreenFrame(const CommandListPtr *commandLists, uint32_t commandListCount) override;
        uint64_t GetCompletedSubmissionSerial() const override { return m_completedSubmissionSerial; }

        /**
         * @brief スワップチェーンの幅を取得
         * @return 幅
         */
        uint32_t GetWidth() const override { return m_width; }

        /**
         * @brief スワップチェーンの高さを取得
         * @return 高さ
         */
        uint32_t GetHeight() const override { return m_height; }

        /**
         * @brief スワップチェーンのフォーマットを取得
         * @return フォーマット
         */
        Format GetFormat() const override { return m_format; }
        PresentationSurfaceDesc GetPresentationSurfaceDesc() const override;
        VariableArray<PresentationSurfaceCandidate> QueryPresentationSurfaces() const override;
        bool IsRequestedSurfacePending() const override { return m_bSurfaceSelectionPending.Load(); }
        bool ConsumePresentationDirty() override;

        uint32_t GetCurrentFrameIndex() const override { return m_currentFrame; }
        uint32_t GetMaxFramesInFlight() const override { return m_framesInFlight; }

        // Vulkan固有の機能
        vk::SwapchainKHR GetVkSwapchain() const { return m_swapChain; }
        vk::SurfaceKHR GetVkSurface() const { return m_surface; }
        vk::Format GetVkFormat() const { return m_vkFormat; }

    private:
        TSharedPtr<VulkanDevice> m_device;
        SwapChainDesc m_desc;
        // インスタンスで VK_EXT_swapchain_colorspace が有効なら HDR の色空間を候補にできる。
        bool m_bSwapchainColorSpaceExtension;
        // この論理デバイスで HDR メタデータを設定する関数。利用できない場合は nullptr。
        PFN_vkSetHdrMetadataEXT m_pfnSetHdrMetadata;

        // 最後に要求された幅と高さ。スワップチェーンを作り直すときに使う。
        // 構築時に寸法を省いた場合は、最初に作成した画像の寸法を使う。
        uint32_t m_requestedWidth = 0;
        uint32_t m_requestedHeight = 0;

        // 作成済みの画像の寸法（作成前は構築時の要求の寸法）。構築のほかは CreateSwapChain だけが書き換える。
        uint32_t m_width = 0;
        uint32_t m_height = 0;
        Format m_format = Format::UNKNOWN;
        uint32_t m_currentImageIndex = 0;

        // Vulkan固有のメンバ
        vk::SwapchainKHR m_swapChain;
        vk::SurfaceKHR m_surface;
        vk::Format m_vkFormat = vk::Format::eUndefined;
        vk::ColorSpaceKHR m_colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        vk::PresentModeKHR m_presentMode = vk::PresentModeKHR::eFifo;

        // スワップチェーンイメージ関連
        VariableArray<vk::Image> m_swapChainImages;
        VariableArray<TSharedPtr<VulkanTexture>> m_backBufferTextures;

        // 同期オブジェクト
        // imageAvailable とフェンスは飛行中のスロットごと（m_currentFrame で引く）。
        VariableArray<vk::Semaphore> m_imageAvailableSemaphores;
        // 描画の完了はスワップチェーンの画像ごと（m_currentImageIndex で引く）。画像 i を取得できたことで、
        // 前に画像 i を表示した present がこのセマフォを待ち終えたことが保証されるので、次の提出が signal してよい。
        // スロットごとにすると、前の present がまだ待っているセマフォを次の提出が signal しうる。
        VariableArray<vk::Semaphore> m_renderFinishedSemaphores;
        VariableArray<vk::Fence> m_inFlightFences;
        VariableArray<uint64_t> m_frameSlotSubmissionSerials;
        // slot ごとに、その slot の提出に含めたコマンドリスト（次にその slot のフェンスを待ったとき完了を通知する）
        VariableArray<VariableArray<TWeakPtr<ICommandList>>> m_frameSlotCommandLists;
        uint32_t m_currentFrame = 0;
        uint64_t m_nextSubmissionSerial = 0;
        uint64_t m_completedSubmissionSerial = 0;
        // 重ねて描くフレームの数（飛行中のスロットの数）。CPU が次のフレームを記録する間に GPU が前のフレームを描く。
        static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;
        // 実際に使うスロットの数。開発ビルドだけ --frames-in-flight（Game が NORVES_FRAMES_IN_FLIGHT へ渡す）で 1 に戻せる。
        // 作成時に 1 回決め、スワップチェーンの寿命の間は変えない。
        uint32_t m_framesInFlight = MAX_FRAMES_IN_FLIGHT;
        bool m_bPresentationDirty = false;
        // 最小化や形式の選び直しで保留した作り直しは、次の BeginFrame で再試行する。
        // 保留中に受け取った表示設定もそのときに反映する。
        bool m_bRecreatePending = false;
        // 作り直しの保留中も、形式を選べなかったときや指定した HDR 方式を使えず SDR を選んだときに立てる。
        // ゲームスレッドもこの値を読み、使える HDR 方式を判定し直す。
        Thread::Atomic<bool> m_bSurfaceSelectionPending{false};
        // 実寸はサーフェスに制限されるため、作り直しが済んだかを寸法の比較だけでは判定できない。
        bool m_bWidthPending = false;
        bool m_bHeightPending = false;
        bool m_bAppliedVSync = true;

        // 初期化メソッド
        void CreateSurface();
        /// @brief スワップチェーンを作成する。幅か高さが 0 で作成を保留した場合は false を返す。
        bool CreateSwapChain(vk::SurfaceFormatKHR surfaceFormat = {});
        bool HasPendingSizeOrVSync() const;
        /// @brief 保存した要求で形式を選び、作り直しを要求した場合だけ true を返す。
        bool TryApplyDisplaySettings();
        /// @brief 使用する提示面が決まったら、指定した HDR 方式を再度探す必要があるかを更新する。
        void OnSurfaceSelected();
        void UpdateHdrMetadata() const;
        void CreateImageViews();
        void CreateSyncObjects();
        /// @brief スワップチェーンの画像の数だけ描画の完了のセマフォを作る（作成と Resize で呼ぶ）
        void CreateRenderFinishedSemaphores();

        // スワップチェーン関連ヘルパー
        /// @brief サーフェスが報告する幅か高さが 0 かどうかを調べる。
        bool IsSurfaceExtentZero();
        /// @brief 作り直しを要求する。すでに保留中なら BeginFrame に任せる。
        /// 選択済みの形式はすぐに作り直すときだけ使い、保留した場合は復帰時に選び直す。
        void RequestRecreate(vk::SurfaceFormatKHR surfaceFormat = {});
        /// @brief スワップチェーンと画像ごとの資源を作り直す。保留した場合は false を返す。
        bool RecreateSwapChain(vk::SurfaceFormatKHR surfaceFormat = {});
        /// @brief バックバッファ・描画の完了のセマフォ・スワップチェーンを破棄する（呼び出し側が GPU のアイドルを待ってから呼ぶ）
        void CleanupSwapChain();
        SwapChainBeginFrameStatus WaitForFrameSlot();
        SwapChainEndFrameResult SubmitFrame(const CommandListPtr *commandLists,
                                           uint32_t commandListCount,
                                           bool bUseImageSemaphores);
        /// @brief slot の提出に含めたコマンドリストへ、その slot の提出番号までの完了を通知して忘れる
        void NotifyFrameSlotCommandListsCompleted(uint32_t frameSlot);
        VariableArray<PresentationSurfaceCandidate> EnumeratePresentationSurfaces(VariableArray<vk::SurfaceFormatKHR>* outFormats) const;
        /// @brief 列挙に失敗した場合や対応する組がない場合は eUndefined を返す。
        vk::SurfaceFormatKHR ChooseSurfaceFormat(HdrMode mode) const;
        vk::PresentModeKHR ChoosePresentMode();
        vk::Extent2D ChooseSwapExtent();
        uint32_t GetMinImageCount();

        PresentationSurfaceCandidate MakeSurfaceCandidate(Format format, vk::ColorSpaceKHR colorSpace) const;
    };

} // namespace NorvesLib::RHI::Vulkan
