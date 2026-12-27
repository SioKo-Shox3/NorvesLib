#include "VulkanSwapChain.h"
#include "VulkanDevice.h"
#include "VulkanFormatTable.h"
#include "VulkanTexture.h"
#include "VulkanCommandList.h"
#include "RHI/PresentModeSelection.h"
#include "RHI/SubmissionSerialAllocator.h"
#include "Debug/StartupProfile.h"
#include "Debug/Stats.h"
#include "Diagnostics/CrashBreadcrumbs.h"
#include "Logging/LogMacros.h"
#if NORVES_ENABLE_LOGGING
#include <vulkan/vk_enum_string_helper.h>
#endif
#include <stdexcept>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include "Container/Containers.h"

// Windowsのインクルード（ヘッダで定義済みだが追加インクルードが必要）
#ifdef _WIN32
#include <Windows.h>
#include <vulkan/vulkan_win32.h>
#endif

namespace NorvesLib::RHI::Vulkan
{

    using namespace NorvesLib::Core::Container;

    namespace
    {
#if NORVES_ENABLE_LOGGING
        const char *HdrModeName(HdrMode mode)
        {
            switch (mode)
            {
            case HdrMode::Off:
                return "Off";
            case HdrMode::Auto:
                return "Auto";
            case HdrMode::ScRGB:
                return "scRGB";
            case HdrMode::HDR10:
                return "HDR10";
            }
            return "不明";
        }
#endif

        bool TryFromVkPresentMode(vk::PresentModeKHR mode, PresentMode& outMode)
        {
            switch (mode)
            {
            case vk::PresentModeKHR::eImmediate:
                outMode = PresentMode::Immediate;
                return true;
            case vk::PresentModeKHR::eMailbox:
                outMode = PresentMode::Mailbox;
                return true;
            case vk::PresentModeKHR::eFifo:
                outMode = PresentMode::Fifo;
                return true;
            case vk::PresentModeKHR::eFifoRelaxed:
                outMode = PresentMode::FifoRelaxed;
                return true;
            default:
                return false;
            }
        }

        vk::PresentModeKHR ToVkPresentMode(PresentMode mode)
        {
            switch (mode)
            {
            case PresentMode::Immediate:
                return vk::PresentModeKHR::eImmediate;
            case PresentMode::Mailbox:
                return vk::PresentModeKHR::eMailbox;
            case PresentMode::Fifo:
                return vk::PresentModeKHR::eFifo;
            case PresentMode::FifoRelaxed:
                return vk::PresentModeKHR::eFifoRelaxed;
            }
            return vk::PresentModeKHR::eFifo;
        }

        // RenderThread のフレームの区間（Debug/Stats.h の区間と同じ記録）。End で破棄より前に閉じられる。
        class FrameStageScope
        {
        public:
#if NORVES_ENABLE_STATS
            explicit FrameStageScope(const char *name)
                : m_Name(NorvesLib::Debug::StatsManager::Get().IsTraceActive() ? name : nullptr),
                  m_StartTime(std::chrono::high_resolution_clock::now())
            {
            }

            ~FrameStageScope()
            {
                End();
            }

            void End()
            {
                if (!m_Name)
                {
                    return;
                }
                const float durationMs = std::chrono::duration<float, std::milli>(
                                             std::chrono::high_resolution_clock::now() - m_StartTime)
                                             .count();
                NorvesLib::Debug::StatsManager::Get().RecordScope(m_Name, "RenderThread", durationMs);
                m_Name = nullptr;
            }

        private:
            const char *m_Name = nullptr;
            std::chrono::high_resolution_clock::time_point m_StartTime;
#else
            explicit FrameStageScope(const char *) {}
            void End() {}
#endif
        public:
            FrameStageScope(const FrameStageScope &) = delete;
            FrameStageScope &operator=(const FrameStageScope &) = delete;
        };

        // 重ねて描くフレームの数を決める。Release は常に上限。開発ビルドだけ --frames-in-flight
        // （Game が NORVES_FRAMES_IN_FLIGHT へ渡す）で 1 から上限までに替えられる。
        uint32_t ResolveFramesInFlight(uint32_t maxFramesInFlight)
        {
            uint32_t framesInFlight = maxFramesInFlight;
#if NORVES_BUILD_DEVELOPMENT
            char *value = nullptr;
            size_t length = 0;
            if (_dupenv_s(&value, &length, "NORVES_FRAMES_IN_FLIGHT") == 0 && value != nullptr)
            {
                char *end = nullptr;
                const unsigned long count = std::strtoul(value, &end, 10);
                if (end != value && end != nullptr && *end == 0 && count >= 1 && count <= maxFramesInFlight)
                {
                    framesInFlight = static_cast<uint32_t>(count);
                }
                else
                {
                    NORVES_LOG_WARNING("VulkanSwapChain",
                                       "NORVES_FRAMES_IN_FLIGHT=%s は 1 から %u までの整数でないので %u を使います",
                                       value, maxFramesInFlight, maxFramesInFlight);
                }
            }
            std::free(value);
#endif
            return framesInFlight;
        }
    } // namespace

    // コンストラクタ
    VulkanSwapChain::VulkanSwapChain(TSharedPtr<VulkanDevice> device, const SwapChainDesc &desc,
                                     bool bSwapchainColorSpaceExtension, PFN_vkSetHdrMetadataEXT pfnSetHdrMetadata)
        : m_device(device), m_desc(desc),
          m_bSwapchainColorSpaceExtension(bSwapchainColorSpaceExtension), m_pfnSetHdrMetadata(pfnSetHdrMetadata),
          m_requestedWidth(desc.width), m_requestedHeight(desc.height),
          m_width(desc.width), m_height(desc.height),
          m_framesInFlight(ResolveFramesInFlight(MAX_FRAMES_IN_FLIGHT))
    {
        NORVES_LOG_INFO("VulkanSwapChain", "FRAMES_IN_FLIGHT count=%u max=%u", m_framesInFlight, MAX_FRAMES_IN_FLIGHT);
        CreateSurface();
        if (CreateSwapChain())
        {
            CreateImageViews();
            CreateRenderFinishedSemaphores();
        }
        else
        {
            m_bRecreatePending = true;
            NORVES_LOG_INFO("VulkanSwapChain", "サーフェスの幅か高さが 0 のため、スワップチェーンの作成を保留します");
        }
        CreateSyncObjects();

        // RHI の資源の破棄を、このスワップチェーンの提出の完了まで遅らせる（通し番号を device へ渡す）
        m_device->BeginDeferredDestroyTracking(m_nextSubmissionSerial + 1);
    }

    // デストラクタ
    VulkanSwapChain::~VulkanSwapChain()
    {
        // デバイスの処理が完了するのを待機
        m_device->WaitIdle();

        // 全 slot の提出が完了したので、まだ通知していないコマンドリストへ伝える（別のスワップチェーンで記録し直せるように）
        for (uint32_t frameSlot = 0; frameSlot < m_frameSlotCommandLists.size(); ++frameSlot)
        {
            NotifyFrameSlotCommandListsCompleted(frameSlot);
        }

        // 全部の提出が完了したので、遅らせた破棄を全部済ませて通し番号を追うのをやめる
        m_device->EndDeferredDestroyTracking();

        // 同期オブジェクトのクリーンアップ（描画の完了のセマフォは画像ごとなので CleanupSwapChain で破棄する）
        for (size_t i = 0; i < m_framesInFlight; i++)
        {
            m_device->GetVkDevice().destroySemaphore(m_imageAvailableSemaphores[i]);
            m_device->GetVkDevice().destroyFence(m_inFlightFences[i]);
        }

        // スワップチェーンのクリーンアップ
        CleanupSwapChain();

        // サーフェスの破棄
        m_device->GetVkInstance().destroySurfaceKHR(m_surface);
    }

    // 現在のバックバッファインデックスを取得
    uint32_t VulkanSwapChain::GetCurrentBackBufferIndex() const
    {
        return m_currentImageIndex;
    }

    // 特定インデックスのバックバッファテクスチャを取得
    TexturePtr VulkanSwapChain::GetBackBuffer(uint32_t index) const
    {
        if (index < m_backBufferTextures.size())
        {
            return m_backBufferTextures[index];
        }
        return nullptr;
    }

    // 現在のバックバッファテクスチャを取得
    TexturePtr VulkanSwapChain::GetCurrentBackBuffer() const
    {
        if (m_currentImageIndex < m_backBufferTextures.size())
        {
            return m_backBufferTextures[m_currentImageIndex];
        }
        return nullptr;
    }

    // スワップチェーンのリサイズ
    void VulkanSwapChain::Resize(uint32_t width, uint32_t height)
    {
        if (width == 0 || height == 0)
        {
            // 最後の有効な要求を残し、サーフェスも最小化されている場合だけ保留する。
            if (!m_bRecreatePending && IsSurfaceExtentZero())
            {
                m_bRecreatePending = true;
                NORVES_LOG_INFO("VulkanSwapChain", "サーフェスの幅か高さが 0 のため、スワップチェーンの作り直しを保留します");
            }
            return;
        }

        m_requestedWidth = width;
        m_requestedHeight = height;
        RequestRecreate();
    }

    void VulkanSwapChain::RequestRecreate(vk::SurfaceFormatKHR surfaceFormat)
    {
        if (m_bRecreatePending)
        {
            return;
        }

        if (IsSurfaceExtentZero())
        {
            m_bRecreatePending = true;
        }
        else
        {
            RecreateSwapChain(surfaceFormat);
        }
        if (m_bRecreatePending)
        {
            NORVES_LOG_INFO("VulkanSwapChain", "スワップチェーンの作り直しを保留します");
        }
    }

    bool VulkanSwapChain::RecreateSwapChain(vk::SurfaceFormatKHR surfaceFormat)
    {
        // 作り直す理由にかかわらず、形式が決まるまで現在の画像を残す。
        if (surfaceFormat.format == vk::Format::eUndefined)
        {
            surfaceFormat = ChooseSurfaceFormat(m_desc.hdrMode);
            if (surfaceFormat.format == vk::Format::eUndefined)
            {
                m_bRecreatePending = true;
                m_bSurfaceSelectionPending.Store(true);
                return false;
            }
        }

        m_device->WaitIdle();
        CleanupSwapChain();
        if (!CreateSwapChain(surfaceFormat))
        {
            m_bRecreatePending = true;
            return false;
        }

        CreateImageViews();
        CreateRenderFinishedSemaphores();
        m_bPresentationDirty = true;
        m_bRecreatePending = false;
        return true;
    }

    void VulkanSwapChain::SetVSync(bool bEnabled)
    {
        if (m_desc.vsync == bEnabled)
        {
            return;
        }

        m_desc.vsync = bEnabled;
        NORVES_LOG_INFO("VulkanSwapChain", "VSync を %s にしました", bEnabled ? "on" : "off");

        RequestRecreate();
    }

    void VulkanSwapChain::ApplyDisplaySettings(const SwapChainDisplaySettings& settings)
    {
        const bool bHdrChanged = settings.Hdr != m_desc.hdrMode;
        const bool bPeakChanged = settings.PeakNits != m_desc.peakNits;

        // 寸法を省いた追加の要求では、まだ反映していない幅や高さも引き継ぐ。
        if (settings.Width != 0)
        {
            m_requestedWidth = settings.Width;
            m_bWidthPending = settings.Width != m_width;
        }
        if (settings.Height != 0)
        {
            m_requestedHeight = settings.Height;
            m_bHeightPending = settings.Height != m_height;
        }
        m_desc.vsync = settings.bVSync;
        m_desc.hdrMode = settings.Hdr;
        m_desc.peakNits = settings.PeakNits;
        if (m_bRecreatePending)
        {
            return;
        }

        if (m_bSurfaceSelectionPending.Load() || bHdrChanged || HasPendingSizeOrVSync())
        {
            TryApplyDisplaySettings();
        }
        else if (bPeakChanged)
        {
            UpdateHdrMetadata();
        }
    }

    bool VulkanSwapChain::HasPendingSizeOrVSync() const
    {
        return m_bWidthPending || m_bHeightPending || m_desc.vsync != m_bAppliedVSync;
    }

    bool VulkanSwapChain::TryApplyDisplaySettings()
    {
        // 形式を選べるまでは GPU の完了を待たず、現在の画像を手放さない。
        const auto selected = ChooseSurfaceFormat(m_desc.hdrMode);
        if (selected.format == vk::Format::eUndefined)
        {
            if (!m_bSurfaceSelectionPending.Load())
            {
                NORVES_LOG_WARNING("VulkanSwapChain", "提示面の形式と色空間を選べなかったため、現在の表示を続けて次のフレームで選び直します");
            }
            m_bSurfaceSelectionPending.Store(true);
            return false;
        }

        if (HasPendingSizeOrVSync() || selected.format != m_vkFormat || selected.colorSpace != m_colorSpace)
        {
            RequestRecreate(selected);
            return true;
        }

        OnSurfaceSelected();
        UpdateHdrMetadata();
        return false;
    }

    void VulkanSwapChain::OnSurfaceSelected()
    {
        const bool bHdr = DescribePresentationSurface(m_format).bHdr;
#if NORVES_ENABLE_LOGGING
        if (m_desc.hdrMode != HdrMode::Off && (bHdr || !m_bSurfaceSelectionPending.Load()))
        {
            const char* requested = HdrModeName(m_desc.hdrMode);
            const char* format = string_VkFormat(static_cast<VkFormat>(m_vkFormat));
            const char* colorSpace = string_VkColorSpaceKHR(static_cast<VkColorSpaceKHR>(m_colorSpace));
            if (bHdr)
            {
                NORVES_LOG_INFO("VulkanSwapChain", "HDR を選択しました（希望=%s 形式=%s 色空間=%s）",
                                requested, format, colorSpace);
            }
            else
            {
                NORVES_LOG_WARNING("VulkanSwapChain", "希望する HDR を利用できないため SDR を選択しました（希望=%s 形式=%s 色空間=%s）",
                                   requested, format, colorSpace);
            }
        }
#endif

        // 方式を指定した場合だけ、OS の切り替え中に選んだ SDR からの復帰を待つ。
        const bool bExplicitHdr = m_desc.hdrMode == HdrMode::ScRGB || m_desc.hdrMode == HdrMode::HDR10;
        m_bSurfaceSelectionPending.Store(bExplicitHdr && !bHdr);
    }

    PresentationSurfaceDesc VulkanSwapChain::GetPresentationSurfaceDesc() const
    {
        // 形式と色空間が一致しない場合も、実際の色空間と伝達関数を呼び出し側に伝える。
        const auto surface = MakeSurfaceCandidate(m_format, m_colorSpace);
        const auto defaults = DescribePresentationSurface(m_format);
        return {surface.ColorSpace, surface.Transfer, defaults.bHdr, defaults.ReferenceWhiteNits};
    }

    bool VulkanSwapChain::ConsumePresentationDirty()
    {
        const bool bWasDirty = m_bPresentationDirty;
        m_bPresentationDirty = false;
        return bWasDirty;
    }

    SwapChainBeginFrameStatus VulkanSwapChain::WaitForFrameSlot()
    {
        const bool bHasFrameSync =
            m_currentFrame < m_inFlightFences.size() &&
            m_currentFrame < m_imageAvailableSemaphores.size() &&
            !m_renderFinishedSemaphores.empty() &&
            m_renderFinishedSemaphores.size() == m_swapChainImages.size() &&
            m_currentFrame < m_frameSlotSubmissionSerials.size();
        if (!Detail::IsAcquireStateReady(m_width,
                                         m_height,
                                         m_device && static_cast<bool>(m_swapChain),
                                         bHasFrameSync))
        {
            return SwapChainBeginFrameStatus::NotReady;
        }

        // 現在のフレームのフェンスが完了するまで待機（RenderThread の区間 RT.WaitFrameFence）
        const vk::Result waitResult = [this]()
        {
            NORVES_STAT_SCOPE_CATEGORY("RT.WaitFrameFence", "RenderThread");
            return m_device->GetVkDevice().waitForFences(
                1,
                &m_inFlightFences[m_currentFrame],
                VK_TRUE,
                UINT64_MAX);
        }();

        const SwapChainBeginFrameStatus fenceStatus = Detail::ClassifyFenceWaitResult(waitResult);
        if (fenceStatus != SwapChainBeginFrameStatus::Success)
        {
            m_device->ThrowIfFatalResult(waitResult, "VulkanSwapChain::WaitForFrameSlot.WaitFence", "フレームのフェンス待機に失敗しました");
            return fenceStatus;
        }
        if (m_frameSlotSubmissionSerials[m_currentFrame] > m_completedSubmissionSerial)
        {
            m_completedSubmissionSerial = m_frameSlotSubmissionSerials[m_currentFrame];
        }
        NotifyFrameSlotCommandListsCompleted(m_currentFrame);
        // 完了した通し番号以下で積んだ RHI の資源を破棄する
        m_device->NotifyDeferredDestroyCompleted(m_completedSubmissionSerial);
        return SwapChainBeginFrameStatus::Success;
    }

    // フレーム開始（フェンス待機＋イメージ取得）
    SwapChainBeginFrameStatus VulkanSwapChain::BeginFrame()
    {
        if (m_bRecreatePending)
        {
            if (IsSurfaceExtentZero())
            {
                return SwapChainBeginFrameStatus::NotReady;
            }
            if (RecreateSwapChain())
            {
                NORVES_LOG_INFO("VulkanSwapChain", "保留していたスワップチェーンの作り直しが完了しました");
                return SwapChainBeginFrameStatus::OutOfDate;
            }
            // 形式を選べずに以前の画像が残っていれば、通常どおり取得を試みる。
            if (!m_swapChain)
            {
                return SwapChainBeginFrameStatus::NotReady;
            }
        }
        else if (m_bSurfaceSelectionPending.Load() && TryApplyDisplaySettings())
        {
            // 作り直した画像を取得する前に、呼び出し側で提示用の資源を更新する。
            return m_bRecreatePending ? SwapChainBeginFrameStatus::NotReady : SwapChainBeginFrameStatus::OutOfDate;
        }

        const SwapChainBeginFrameStatus slotStatus = WaitForFrameSlot();
        if (slotStatus != SwapChainBeginFrameStatus::Success)
        {
            return slotStatus;
        }

#if NORVES_BUILD_DEVELOPMENT
        if (m_device->ConsumeForcedDeviceLost(ForcedDeviceLostPoint::Acquire))
        {
            m_device->ThrowForcedDeviceLost("VulkanSwapChain::BeginFrame.AcquireImage", "スワップチェーンの画像取得に失敗しました（注入）");
        }
#endif

        // 次の画像を取得（RenderThread の区間 RT.AcquireImage）
        uint32_t imageIndex = 0;
        const vk::Result acquireResult = [this, &imageIndex]()
        {
            NORVES_STAT_SCOPE_CATEGORY("RT.AcquireImage", "RenderThread");
            return m_device->GetVkDevice().acquireNextImageKHR(
                m_swapChain,
                UINT64_MAX,
                m_imageAvailableSemaphores[m_currentFrame],
                nullptr,
                &imageIndex);
        }();

        const SwapChainBeginFrameStatus acquireStatus = Detail::ClassifyAcquireResult(acquireResult);
        if (acquireStatus == SwapChainBeginFrameStatus::OutOfDate)
        {
            RequestRecreate();
            // 画像が変わるまで、呼び出し側でも提示用の資源を作り直さずに待つ。
            return m_bRecreatePending ? SwapChainBeginFrameStatus::NotReady : acquireStatus;
        }
        if (acquireStatus != SwapChainBeginFrameStatus::Success)
        {
            m_device->ThrowIfFatalResult(acquireResult, "VulkanSwapChain::BeginFrame.AcquireImage", "スワップチェーンの画像取得に失敗しました");
            return acquireStatus;
        }

        m_currentImageIndex = imageIndex;
        // ここから提出までは記録中（WaitIdle の後も、この記録が提出される通し番号で積んだ分を残す）
        m_device->NotifyDeferredDestroyFrameRecordingBegan();

        return SwapChainBeginFrameStatus::Success;
    }

    SwapChainBeginFrameStatus VulkanSwapChain::BeginOffscreenFrame()
    {
        const SwapChainBeginFrameStatus slotStatus = WaitForFrameSlot();
        if (slotStatus == SwapChainBeginFrameStatus::Success)
        {
            m_device->NotifyDeferredDestroyFrameRecordingBegan();
        }
        return slotStatus;
    }

    // フレーム終了（セマフォ同期付きサブミット＋プレゼント）
    SwapChainEndFrameResult VulkanSwapChain::EndFrame(CommandListPtr commandList)
    {
        return EndFrame(&commandList, 1u);
    }

    // フレーム終了（複数のコマンドリストを 1 回でサブミット＋プレゼント）
    SwapChainEndFrameResult VulkanSwapChain::EndFrame(const CommandListPtr *commandLists, uint32_t commandListCount)
    {
        SwapChainEndFrameResult result = SubmitFrame(commandLists, commandListCount, true);
        if (result.HasError())
        {
            return result;
        }

        // プレゼント（RenderThread の区間 RT.Present。作り直しも含める）
        Core::Diagnostics::SetCrashThreadStage(Core::Diagnostics::CrashThreadRole::Render, "Present");
        FrameStageScope presentStage("RT.Present");
        vk::PresentInfoKHR presentInfo = {};
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &m_renderFinishedSemaphores[m_currentImageIndex];
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &m_swapChain;
        presentInfo.pImageIndices = &m_currentImageIndex;

        vk::Result presentResult;
        {
            // 提出と同じキューなので、描画の提出・待機と同時に触らない
            Thread::ScopedLock queueLock(m_device->GetGraphicsQueueMutex());
            presentResult = m_device->GetPresentQueue().presentKHR(&presentInfo);
        }

        result.bPresented = presentResult == vk::Result::eSuccess || presentResult == vk::Result::eSuboptimalKHR;
        if (result.bPresented)
        {
            Debug::StartupProfile::NoteFramePresented();
        }

        if (presentResult == vk::Result::eErrorOutOfDateKHR || presentResult == vk::Result::eSuboptimalKHR)
        {
            RequestRecreate();
        }
        else if (presentResult != vk::Result::eSuccess)
        {
            m_device->ThrowIfFatalResult(presentResult, "VulkanSwapChain::EndFrame.Present", "フレームの表示に失敗しました");
            result.Status = SwapChainEndFrameStatus::PresentationFailed;
            return result;
        }

        // 次のフレームに進む
        m_currentFrame = (m_currentFrame + 1) % m_framesInFlight;
        return result;
    }

    SwapChainEndFrameResult VulkanSwapChain::EndOffscreenFrame(const CommandListPtr *commandLists, uint32_t commandListCount)
    {
        const SwapChainEndFrameResult result = SubmitFrame(commandLists, commandListCount, false);
        if (!result.HasError())
        {
            m_currentFrame = (m_currentFrame + 1) % m_framesInFlight;
        }
        return result;
    }

    SwapChainEndFrameResult VulkanSwapChain::SubmitFrame(const CommandListPtr *commandLists,
                                                        uint32_t commandListCount,
                                                        bool bUseImageSemaphores)
    {
        SwapChainEndFrameResult result;
        // 束の検査から提出までを RenderThread の区間 RT.Submit として取る（表示の前に閉じる）
        FrameStageScope submitStage("RT.Submit");
        VariableArray<VulkanCommandList *> batchLists;
        VariableArray<vk::CommandBuffer> cmdBuffers;
        // 画面に出さないフレームは画像を取らず、m_renderFinishedSemaphores も提示も使わないため、
        // 画像の添え字は通常のフレームでだけ検査する。
        if (m_currentFrame >= m_frameSlotCommandLists.size() ||
            (bUseImageSemaphores && m_currentImageIndex >= m_renderFinishedSemaphores.size()) ||
            !VulkanCommandList::CollectSubmissionBatch(commandLists, commandListCount, batchLists, cmdBuffers))
        {
            // 拒否した束の中身は再利用させない（全リストを中止する）
            VulkanCommandList::AbortSubmissionBatch(commandLists, commandListCount);
            m_device->NotifyDeferredDestroyFrameRecordingAborted();
            result.Status = SwapChainEndFrameStatus::InvalidCommandList;
            return result;
        }

        // セマフォ同期付きでサブミット
        // 出してある sparse の結び付けの完了も待つ（結んだタイルを読む描画より前に結び付けを終える）。
        // タイムラインの最新の値を待つので、送信に失敗しても戻す必要はない。
        // 描画の完了を通知する値の割り当てと提出は、結び付けの提出と同じミューテックスの下で行う
        // （タイルを外す結び付けが、この描画の完了を待てるようにする。失敗したときは窓口の破棄で値が戻る）。
        // 待つ値・通知する値の配列は、それぞれのセマフォと同じ並びで、バイナリのセマフォの値は使われない。
        VulkanDevice::GraphicsSubmitScope submitScope(*m_device);
        vk::Semaphore waitSemaphores[2]{};
        vk::PipelineStageFlags waitStages[2]{vk::PipelineStageFlagBits::eAllCommands,
                                            vk::PipelineStageFlagBits::eAllCommands};
        uint64_t waitValues[2]{};
        vk::Semaphore signalSemaphores[2]{};
        uint64_t signalValues[2]{};
        uint32_t waitCount = 0;
        uint32_t signalCount = 0;
        if (bUseImageSemaphores)
        {
            waitSemaphores[0] = m_imageAvailableSemaphores[m_currentFrame];
            waitStages[0] = vk::PipelineStageFlagBits::eColorAttachmentOutput;
            waitCount = 1;
            // 描画の完了は取得した画像のセマフォへ通知する（提示がそれを待つ）
            signalSemaphores[0] = m_renderFinishedSemaphores[m_currentImageIndex];
            signalCount = 1;
        }

        const bool bHasSparseBindWait = submitScope.GetSparseBindWait(waitSemaphores[waitCount], waitValues[waitCount]);
        if (bHasSparseBindWait)
        {
            ++waitCount;
        }
        const bool bHasRenderSignal = submitScope.AcquireRenderSignal(signalSemaphores[signalCount], signalValues[signalCount]);
        if (bHasRenderSignal)
        {
            ++signalCount;
        }
        vk::TimelineSemaphoreSubmitInfo timelineInfo{};
        timelineInfo.waitSemaphoreValueCount = waitCount;
        timelineInfo.pWaitSemaphoreValues = waitValues;
        timelineInfo.signalSemaphoreValueCount = signalCount;
        timelineInfo.pSignalSemaphoreValues = signalValues;
        vk::SubmitInfo submitInfo{};
        if (bHasSparseBindWait || bHasRenderSignal)
        {
            submitInfo.pNext = &timelineInfo;
        }
        submitInfo.waitSemaphoreCount = waitCount;
        submitInfo.pWaitSemaphores = waitCount > 0 ? waitSemaphores : nullptr;
        submitInfo.pWaitDstStageMask = waitCount > 0 ? waitStages : nullptr;
        submitInfo.commandBufferCount = static_cast<uint32_t>(cmdBuffers.size());
        submitInfo.pCommandBuffers = cmdBuffers.data();
        submitInfo.signalSemaphoreCount = signalCount;
        submitInfo.pSignalSemaphores = signalCount > 0 ? signalSemaphores : nullptr;

        vk::Result resetResult = vk::Result::eSuccess;
        vk::Result submitResult = vk::Result::eSuccess;
        uint64_t submittedSerial = 0u;
        const Detail::GPUTimestampSubmissionSequenceStatus submissionStatus =
            Detail::ExecuteCommandListBatchSubmissionSequence(
                batchLists,
                true,
                [&](uint64_t& outSerial)
                {
                    return RHI::Detail::TryAllocateSubmissionSerial(
                        m_nextSubmissionSerial,
                        outSerial);
                },
                [&]()
                {
                    resetResult = m_device->GetVkDevice().resetFences(m_inFlightFences[m_currentFrame]);
                    return resetResult == vk::Result::eSuccess;
                },
                [&]()
                {
                    submitResult = m_device->GetGraphicsQueue().submit(
                        1, &submitInfo, m_inFlightFences[m_currentFrame]);
                    if (submitResult != vk::Result::eSuccess)
                    {
                        return false;
                    }
                    submitScope.Commit();
                    return true;
                },
                submittedSerial);
        if (submissionStatus == Detail::GPUTimestampSubmissionSequenceStatus::SerialAllocationFailed)
        {
            m_device->NotifyDeferredDestroyFrameRecordingAborted();
            result.Status = SwapChainEndFrameStatus::SubmissionSerialExhausted;
            return result;
        }
        if (submissionStatus == Detail::GPUTimestampSubmissionSequenceStatus::FenceResetFailed)
        {
            m_device->NotifyDeferredDestroyFrameRecordingAborted();
            m_device->ThrowIfFatalResult(resetResult, "VulkanSwapChain::SubmitFrame.ResetFence", "フレームのフェンスのリセットに失敗しました");
            result.Status = SwapChainEndFrameStatus::FenceResetFailed;
            return result;
        }
        if (submissionStatus == Detail::GPUTimestampSubmissionSequenceStatus::QueueSubmitFailed)
        {
            // リセット済みのフェンスが未通知のため、このスワップチェーンは再利用できない。
            m_device->NotifyDeferredDestroyFrameRecordingAborted();
            m_device->ThrowIfFatalResult(submitResult, "VulkanSwapChain::SubmitFrame.QueueSubmit", "フレームの送信に失敗しました");
            result.Status = SwapChainEndFrameStatus::SubmitFailed;
            return result;
        }
        m_nextSubmissionSerial = submittedSerial;
        m_frameSlotSubmissionSerials[m_currentFrame] = submittedSerial;
        // 以後に手放す RHI の資源は、次の提出の完了まで生かす
        m_device->NotifyDeferredDestroySubmitted(submittedSerial);
        result.SubmissionSerial = submittedSerial;
        if (bUseImageSemaphores)
        {
            Debug::StartupProfile::NoteFrameSubmitted();
        }
        // この slot のフェンスを次に待ったとき、束の全リストへ完了を通知する
        VariableArray<TWeakPtr<ICommandList>> &slotCommandLists = m_frameSlotCommandLists[m_currentFrame];
        for (uint32_t index = 0; index < commandListCount; ++index)
        {
            slotCommandLists.push_back(commandLists[index]);
        }

#if NORVES_BUILD_DEVELOPMENT
        // 終了処理のフェンス待ちが戻るよう、実際に提出してフェンスが通知される状態にしてから注入する。
        if (m_device->ConsumeForcedDeviceLost(ForcedDeviceLostPoint::Submit))
        {
            m_device->ThrowForcedDeviceLost("VulkanSwapChain::SubmitFrame.QueueSubmit", "フレームの送信に失敗しました（注入）");
        }
#endif

        submitStage.End();
        result.Status = SwapChainEndFrameStatus::Success;
        return result;
    }

    void VulkanSwapChain::NotifyFrameSlotCommandListsCompleted(uint32_t frameSlot)
    {
        if (frameSlot >= m_frameSlotCommandLists.size() || frameSlot >= m_frameSlotSubmissionSerials.size())
        {
            return;
        }
        const uint64_t completedSerial = m_frameSlotSubmissionSerials[frameSlot];
        for (const TWeakPtr<ICommandList> &weakCommandList : m_frameSlotCommandLists[frameSlot])
        {
            if (TSharedPtr<ICommandList> commandList = weakCommandList.lock())
            {
                commandList->NotifySubmissionCompleted(completedSerial);
            }
        }
        m_frameSlotCommandLists[frameSlot].clear();
    }

    // サーフェスの作成
    void VulkanSwapChain::CreateSurface()
    {
#ifdef _WIN32
        // Windowsプラットフォーム用のサーフェス作成
        if (m_desc.windowHandle.WindowType != Core::Platform::NativeWindowHandle::Type::Win32)
        {
            throw std::runtime_error("ウィンドウハンドルの種別がWin32ではありません");
        }
        if (m_desc.windowHandle.Handle1 == nullptr || m_desc.windowHandle.Handle2 == nullptr)
        {
            throw std::runtime_error("Win32ウィンドウハンドルが無効です");
        }

        vk::Win32SurfaceCreateInfoKHR createInfo = {};
        createInfo.hwnd = static_cast<HWND>(m_desc.windowHandle.Handle1);
        createInfo.hinstance = static_cast<HINSTANCE>(m_desc.windowHandle.Handle2);

        auto surfaceResult = m_device->GetVkInstance().createWin32SurfaceKHR(createInfo);
        if (surfaceResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("Win32サーフェスの作成に失敗しました");
        }
        m_surface = surfaceResult.value;
#else
        // 他のプラットフォーム用のサーフェス作成はここに追加
        throw std::runtime_error("このプラットフォームではサーフェスの作成がサポートされていません");
#endif
    }

    // スワップチェーンの作成
    bool VulkanSwapChain::CreateSwapChain(vk::SurfaceFormatKHR surfaceFormat)
    {
        // サーフェスのケイパビリティを取得
        auto capabilitiesResult = m_device->GetVkPhysicalDevice().getSurfaceCapabilitiesKHR(m_surface);
        if (capabilitiesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("サーフェスケーパビリティの取得に失敗しました");
        }
        vk::SurfaceCapabilitiesKHR capabilities = capabilitiesResult.value;

        const bool bTransferSrcSupported =
            (capabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc) !=
            vk::ImageUsageFlags{};
        if (!bTransferSrcSupported)
        {
            NORVES_LOG_WARNING("VulkanSwapChain",
                               "SourceMissingTransferSrc: swapchain image does not support transfer source");
        }

        if (surfaceFormat.format == vk::Format::eUndefined)
        {
            surfaceFormat = ChooseSurfaceFormat(m_desc.hdrMode);
            if (surfaceFormat.format == vk::Format::eUndefined)
            {
                throw std::runtime_error("提示面の形式と色空間を選択できませんでした");
            }
        }
        m_vkFormat = surfaceFormat.format;
        m_colorSpace = surfaceFormat.colorSpace;
        m_format = FromVkFormatFromTable(m_vkFormat);

        // プレゼントモードを選択
        m_presentMode = ChoosePresentMode();

        // 作り直しの判断後に最小化されることもあるため、作成に使う幅と高さも確認する。
        vk::Extent2D extent = ChooseSwapExtent();
        if (extent.width == 0 || extent.height == 0)
        {
            return false;
        }

        // 画像の最小数（ダブルバッファリング + 1）
        uint32_t imageCount = GetMinImageCount();

        // スワップチェーン作成情報の設定
        vk::SwapchainCreateInfoKHR createInfo = {};
        createInfo.surface = m_surface;
        createInfo.minImageCount = imageCount;
        createInfo.imageFormat = m_vkFormat;
        createInfo.imageColorSpace = m_colorSpace;
        createInfo.imageExtent = extent;
        createInfo.imageArrayLayers = 1;                                  // 通常のイメージではレイヤー数は1
        createInfo.imageUsage = vk::ImageUsageFlagBits::eColorAttachment;
        if (bTransferSrcSupported)
        {
            createInfo.imageUsage = createInfo.imageUsage | vk::ImageUsageFlagBits::eTransferSrc;
        }

        // キューファミリーインデックスの取得
        // 注: GetGraphicsQueueFamilyIndex をグラフィックスとプレゼント両方に使用
        // （通常は同じキューファミリーがプレゼントもサポート）
        uint32_t graphicsQueueFamily = m_device->GetGraphicsQueueFamilyIndex();
        VariableArray<uint32_t> queueFamilyIndices = {graphicsQueueFamily};

        // キューファミリーの共有モードを設定（単一キューファミリーなので排他モード）
        createInfo.imageSharingMode = vk::SharingMode::eExclusive;
        createInfo.queueFamilyIndexCount = 0;
        createInfo.pQueueFamilyIndices = nullptr;

        // 追加の変換指定（通常は変換なし）
        createInfo.preTransform = capabilities.currentTransform;
        createInfo.compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque; // アルファ合成なし
        createInfo.presentMode = m_presentMode;
        createInfo.clipped = VK_TRUE;      // 隠れたピクセルのクリッピングを許可
        createInfo.oldSwapchain = nullptr; // 古いスワップチェーンはない

        // スワップチェーンの作成
        auto swapChainResult = m_device->GetVkDevice().createSwapchainKHR(createInfo);
        if (swapChainResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("スワップチェーンの作成に失敗しました");
        }
        m_swapChain = swapChainResult.value;

        UpdateHdrMetadata();

        // スワップチェーンイメージの取得
        auto imagesResult = m_device->GetVkDevice().getSwapchainImagesKHR(m_swapChain);
        if (imagesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("スワップチェーンイメージの取得に失敗しました");
        }
        // std::vectorからVariableArrayへコピー
        const auto &images = imagesResult.value;
        m_swapChainImages.reserve(images.size());
        for (const auto &image : images)
        {
            m_swapChainImages.push_back(image);
        }

        // 作成したスワップチェーンのサイズを保存
        m_width = extent.width;
        m_height = extent.height;
        m_bWidthPending = false;
        m_bHeightPending = false;
        m_bAppliedVSync = m_desc.vsync;
        OnSurfaceSelected();

        // 構築時に寸法を省いた場合は、作成した寸法を以後の要求に使う。
        if (m_requestedWidth == 0 || m_requestedHeight == 0)
        {
            m_requestedWidth = extent.width;
            m_requestedHeight = extent.height;
        }
        return true;
    }

    void VulkanSwapChain::UpdateHdrMetadata() const
    {
        if (m_colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT && m_pfnSetHdrMetadata != nullptr)
        {
            // Rec.2020 の原色、D65 の白色点、輝度を設定する。
            const VkHdrMetadataEXT metadata{
                .sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                .displayPrimaryRed = {0.708f, 0.292f},
                .displayPrimaryGreen = {0.170f, 0.797f},
                .displayPrimaryBlue = {0.131f, 0.046f},
                .whitePoint = {0.3127f, 0.3290f},
                .maxLuminance = m_desc.peakNits,
                .minLuminance = 0.0f,
                .maxContentLightLevel = m_desc.peakNits,
                .maxFrameAverageLightLevel = 0.0f}; // 最大フレーム平均輝度は不明。
            const VkSwapchainKHR swapChain = static_cast<VkSwapchainKHR>(m_swapChain);
            m_pfnSetHdrMetadata(static_cast<VkDevice>(m_device->GetVkDevice()), 1, &swapChain, &metadata);
        }
    }

    // イメージビューの作成
    void VulkanSwapChain::CreateImageViews()
    {
        // バックバッファテクスチャの配列をリサイズ
        m_backBufferTextures.resize(m_swapChainImages.size());

        for (size_t i = 0; i < m_swapChainImages.size(); i++)
        {
            // テクスチャ記述子の設定
            TextureDesc textureDesc = {};
            textureDesc.Width = m_width;
            textureDesc.Height = m_height;
            textureDesc.TextureFormat = m_format;
            textureDesc.Usage = ResourceUsage::RenderTarget;
            auto capabilitiesResult = m_device->GetVkPhysicalDevice().getSurfaceCapabilitiesKHR(m_surface);
            if (capabilitiesResult.result == vk::Result::eSuccess &&
                (capabilitiesResult.value.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc) !=
                    vk::ImageUsageFlags{})
            {
                textureDesc.Usage = textureDesc.Usage | ResourceUsage::TransferSrc;
            }

            // VulkanTextureを作成（既存のvk::Imageを使用）
            m_backBufferTextures[i] = MakeShared<VulkanTexture>(m_device, textureDesc, m_swapChainImages[i]);
        }
    }

    // 同期オブジェクトの作成
    void VulkanSwapChain::CreateSyncObjects()
    {
        m_imageAvailableSemaphores.resize(m_framesInFlight);
        m_inFlightFences.resize(m_framesInFlight);
        m_frameSlotSubmissionSerials.resize(m_framesInFlight, 0);
        m_frameSlotCommandLists.resize(m_framesInFlight);

        vk::SemaphoreCreateInfo semaphoreInfo = {};

        vk::FenceCreateInfo fenceInfo = {};
        fenceInfo.flags = vk::FenceCreateFlagBits::eSignaled; // 初期状態はシグナル

        for (size_t i = 0; i < m_framesInFlight; i++)
        {
            m_imageAvailableSemaphores[i] = m_device->GetVkDevice().createSemaphore(semaphoreInfo).value;
            m_inFlightFences[i] = m_device->GetVkDevice().createFence(fenceInfo).value;
        }
    }

    // 描画の完了のセマフォを画像の数だけ作る
    void VulkanSwapChain::CreateRenderFinishedSemaphores()
    {
        vk::SemaphoreCreateInfo semaphoreInfo = {};
        m_renderFinishedSemaphores.resize(m_swapChainImages.size());
        for (size_t i = 0; i < m_renderFinishedSemaphores.size(); i++)
        {
            m_renderFinishedSemaphores[i] = m_device->GetVkDevice().createSemaphore(semaphoreInfo).value;
        }
    }

    // スワップチェーンのクリーンアップ
    void VulkanSwapChain::CleanupSwapChain()
    {
        // 作り直しが保留になった場合も、破棄した画像をバックバッファの数に含めない。
        m_backBufferTextures.clear();
        m_swapChainImages.clear();
        m_bPresentationDirty = false;

        // 画像ごとの描画の完了のセマフォを破棄（呼び出し側の WaitIdle で present の待ちも終わっている）
        for (vk::Semaphore semaphore : m_renderFinishedSemaphores)
        {
            m_device->GetVkDevice().destroySemaphore(semaphore);
        }
        m_renderFinishedSemaphores.clear();

        // スワップチェーンを破棄
        if (m_swapChain)
        {
            m_device->GetVkDevice().destroySwapchainKHR(m_swapChain);
            m_swapChain = nullptr;
        }
    }

    VariableArray<PresentationSurfaceCandidate> VulkanSwapChain::QueryPresentationSurfaces() const
    {
        return EnumeratePresentationSurfaces(nullptr);
    }

    VariableArray<PresentationSurfaceCandidate> VulkanSwapChain::EnumeratePresentationSurfaces(
        VariableArray<vk::SurfaceFormatKHR>* outFormats) const
    {
        // 描画中の照会でも、作り直しで変わるスワップチェーンや表示設定には触れない。
        const auto physicalDevice = m_device->GetVkPhysicalDevice();
        VariableArray<vk::SurfaceFormatKHR> availableFormats;
        uint32_t count = 0;
        vk::Result result;
        // Debug でも列挙の失敗を呼び出し側で扱えるよう、結果を直接受け取る。
        do
        {
            result = physicalDevice.getSurfaceFormatsKHR(m_surface, &count, nullptr);
            if (result == vk::Result::eSuccess && count != 0)
            {
                availableFormats.resize(count);
                result = physicalDevice.getSurfaceFormatsKHR(m_surface, &count, availableFormats.data());
            }
        } while (result == vk::Result::eIncomplete);

        if (result != vk::Result::eSuccess || count == 0)
        {
            return {};
        }
        availableFormats.resize(count);

        // 選んだ添字で元の組を取り出せるよう、未知の形式や色空間も列挙順に残す。
        VariableArray<PresentationSurfaceCandidate> candidates;
        candidates.reserve(availableFormats.size());
        for (const auto& surface : availableFormats)
        {
            candidates.push_back(MakeSurfaceCandidate(FromVkFormatFromTable(surface.format), surface.colorSpace));
        }
        if (outFormats)
        {
            outFormats->swap(availableFormats);
        }
        return candidates;
    }

    vk::SurfaceFormatKHR VulkanSwapChain::ChooseSurfaceFormat(HdrMode mode) const
    {
        VariableArray<vk::SurfaceFormatKHR> formats;
        const auto candidates = EnumeratePresentationSurfaces(&formats);
        const uint32_t index = RHI::Detail::ChoosePresentationSurface(
            candidates.data(), static_cast<uint32_t>(candidates.size()), mode);
        if (index == kNoPresentationSurface)
        {
            return {};
        }
        return formats[index];
    }

    // プレゼントモードの選択
    vk::PresentModeKHR VulkanSwapChain::ChoosePresentMode()
    {
        // 利用可能なプレゼントモードを取得
        auto presentModesResult = m_device->GetVkPhysicalDevice().getSurfacePresentModesKHR(m_surface);
        if (presentModesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("プレゼントモードの取得に失敗しました");
        }

        VariableArray<PresentMode> availableModes;
        availableModes.reserve(presentModesResult.value.size());
        for (const auto vkMode : presentModesResult.value)
        {
            PresentMode mode;
            if (TryFromVkPresentMode(vkMode, mode))
            {
                availableModes.push_back(mode);
            }
        }

        return ToVkPresentMode(RHI::Detail::SelectPresentMode(
            availableModes.data(), static_cast<uint32_t>(availableModes.size()), m_desc.vsync));
    }

    bool VulkanSwapChain::IsSurfaceExtentZero()
    {
        auto capabilitiesResult = m_device->GetVkPhysicalDevice().getSurfaceCapabilitiesKHR(m_surface);
        if (capabilitiesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("サーフェスケーパビリティの取得に失敗しました");
        }

        const vk::Extent2D extent = capabilitiesResult.value.currentExtent;
        return extent.width != UINT32_MAX && (extent.width == 0 || extent.height == 0);
    }

    // スワップチェーンの範囲の選択
    vk::Extent2D VulkanSwapChain::ChooseSwapExtent()
    {
        auto capabilitiesResult = m_device->GetVkPhysicalDevice().getSurfaceCapabilitiesKHR(m_surface);
        if (capabilitiesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("サーフェスケーパビリティの取得に失敗しました");
        }
        vk::SurfaceCapabilitiesKHR capabilities = capabilitiesResult.value;

        // currentExtentが特殊値でなければ、それを使用
        if (capabilities.currentExtent.width != UINT32_MAX)
        {
            return capabilities.currentExtent;
        }
        else
        {
            // サーフェスが寸法を指定しない場合は、最後に要求された寸法を使う。
            vk::Extent2D actualExtent = {m_requestedWidth, m_requestedHeight};

            // 最小・最大の制約内に収める
            actualExtent.width = std::clamp(actualExtent.width,
                                            capabilities.minImageExtent.width,
                                            capabilities.maxImageExtent.width);
            actualExtent.height = std::clamp(actualExtent.height,
                                             capabilities.minImageExtent.height,
                                             capabilities.maxImageExtent.height);

            return actualExtent;
        }
    }

    // 最小イメージ数の取得
    uint32_t VulkanSwapChain::GetMinImageCount()
    {
        auto capabilitiesResult = m_device->GetVkPhysicalDevice().getSurfaceCapabilitiesKHR(m_surface);
        if (capabilitiesResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("サーフェスケーパビリティの取得に失敗しました");
        }
        vk::SurfaceCapabilitiesKHR capabilities = capabilitiesResult.value;

        // トリプルバッファリングを推奨するが、サポートされる最大数を超えないようにする
        uint32_t imageCount = capabilities.minImageCount + 1;

        if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount)
        {
            imageCount = capabilities.maxImageCount;
        }

        return imageCount;
    }

    PresentationSurfaceCandidate VulkanSwapChain::MakeSurfaceCandidate(Format format, vk::ColorSpaceKHR colorSpace) const
    {
        if (colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
        {
            return {format, PresentationColorSpace::Rec709D65, PresentationTransfer::SRGB};
        }
        if (m_bSwapchainColorSpaceExtension)
        {
            if (colorSpace == vk::ColorSpaceKHR::eExtendedSrgbLinearEXT)
            {
                return {format, PresentationColorSpace::Rec709D65, PresentationTransfer::Linear};
            }
            if (colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT)
            {
                return {format, PresentationColorSpace::Rec2020D65, PresentationTransfer::PQ};
            }
        }
        return {format, PresentationColorSpace::Unknown, PresentationTransfer::Unknown};
    }

} // namespace NorvesLib::RHI::Vulkan
