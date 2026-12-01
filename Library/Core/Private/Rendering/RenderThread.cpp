#include "Rendering/RenderThread.h"
#include "Rendering/RenderingCoordinator.h"
#include "Engine/Engine.h"
#include "RHI/IDevice.h"
#include "Debug/Stats.h"
#include "Logging/LogMacros.h"
#include <chrono>
#include <cstdlib>
#include <exception>

namespace NorvesLib::Core::Rendering
{

    namespace
    {
        // 環境変数 NORVES_DEBUG_DROP_RENDER_FRAME_INTERVAL の値（2〜1000の整数）。無い・不正なら0。
        uint32_t ReadDebugDropRenderFrameInterval()
        {
            char* value = nullptr;
            size_t length = 0;
            uint32_t interval = 0;
            if (_dupenv_s(&value, &length, "NORVES_DEBUG_DROP_RENDER_FRAME_INTERVAL") == 0 && value)
            {
                char* end = nullptr;
                const unsigned long parsed = std::strtoul(value, &end, 10);
                if (end != value && *end == '\0' && parsed >= 2ul && parsed <= 1000ul)
                {
                    interval = static_cast<uint32_t>(parsed);
                }
            }
            std::free(value);
            return interval;
        }

        // GameThread の歩調合わせを使うか。開発ビルドだけ環境変数 NORVES_GT_PACING（0 で off、1 で on。
        // Game の --gt-pacing=off|on が設定する）で替えられる。既定は on。
        bool ReadGameThreadPacingEnabled()
        {
#if NORVES_BUILD_DEVELOPMENT
            char* value = nullptr;
            size_t length = 0;
            bool bEnabled = true;
            if (_dupenv_s(&value, &length, "NORVES_GT_PACING") == 0 && value)
            {
                bEnabled = !(value[0] == '0' && value[1] == '\0');
            }
            std::free(value);
            return bEnabled;
#else
            return true;
#endif
        }
    } // namespace

    // ========================================
    // RenderThread
    // ========================================

    RenderThread::~RenderThread()
    {
        Shutdown();
    }

    bool RenderThread::Initialize(RenderingCoordinator *coordinator)
    {
        if (!coordinator)
        {
            return false;
        }

        m_Coordinator = coordinator;
        m_State.Store(static_cast<uint8_t>(RenderThreadState::Stopped), std::memory_order_release);
        m_DebugDropRenderFrameInterval = ReadDebugDropRenderFrameInterval();
        m_DebugDroppedRenderFrameCount = 0;
        if (m_DebugDropRenderFrameInterval != 0)
        {
            NORVES_LOG_INFO("Rendering",
                            "stage=debug_drop_render_frames interval=%u（フレーム番号がこの倍数のパケットを描かずに捨てる）",
                            m_DebugDropRenderFrameInterval);
        }
        return true;
    }

    void RenderThread::Start()
    {
        Thread::ScopedLock lock(m_FrameMutex);

        auto currentState = GetState();
        if (currentState != RenderThreadState::Stopped)
        {
            return;
        }

        m_State.Store(static_cast<uint8_t>(RenderThreadState::Starting), std::memory_order_release);
        m_bShouldExit.Store(false, std::memory_order_release);
        m_bNewFrameReady.Store(false, std::memory_order_release);
        m_bFrameComplete.Store(true, std::memory_order_release);
        m_Stats = ThreadStats{};
        m_PublishedFramesRendered.Store(0, std::memory_order_release);
        m_SubmittedPacketCount = 0;
        m_DroppedPacketCount = 0;
        m_bAssetGpuFlushWindowRequested = false;
        m_bAssetGpuFlushWindowReady = false;
        m_bReportAssetGpuFlushWindowResume = false;
        m_AssetGpuFlushWindowId = 0;
        m_AssetGpuFlushWindowReadyFrames = 0;
        m_AssetGpuFlushWindowResumeId = 0;
        m_AssetGpuFlushWindowResumeReadyFrames = 0;

        // スレッドを作成して開始
        m_Thread = Container::MakeUnique<Thread::Thread>([this]()
                                                         { RenderLoop(); });
#if NORVES_ENABLE_STATS
        // 統計のタイムラインと Chrome trace が、切り出した区間に関係なくこのスレッドを RenderThread と呼べるように名前を付ける
        m_Thread->SetName(Container::String("RenderThread"));
#endif

        m_State.Store(static_cast<uint8_t>(RenderThreadState::Running), std::memory_order_release);
    }

    void RenderThread::Stop()
    {
        m_FrameMutex.Lock();

        auto currentState = GetState();
        if (currentState != RenderThreadState::Running &&
            currentState != RenderThreadState::Starting)
        {
            m_FrameMutex.Unlock();
            return;
        }

        m_State.Store(static_cast<uint8_t>(RenderThreadState::Stopping), std::memory_order_release);

        // 終了フラグを設定
        m_bShouldExit.Store(true, std::memory_order_release);

        if (m_CurrentPacket &&
            m_CurrentPacket->CompareExchangeState(FramePacketState::Queued,
                                                  FramePacketState::Recycling))
        {
            m_CurrentPacket->Clear();
            m_CurrentPacket->SetState(FramePacketState::Empty);
        }

        // RenderLoop待機とWaitForIdle待機の両方を解除
        m_CurrentPacket = nullptr;
        m_bNewFrameReady.Store(false, std::memory_order_release);
        m_bFrameComplete.Store(true, std::memory_order_release);
        m_bAssetGpuFlushWindowRequested = false;
        m_bAssetGpuFlushWindowReady = false;
        m_bReportAssetGpuFlushWindowResume = false;
        m_AssetGpuFlushWindowId = 0;
        m_AssetGpuFlushWindowReadyFrames = 0;
        m_AssetGpuFlushWindowResumeId = 0;
        m_AssetGpuFlushWindowResumeReadyFrames = 0;
        m_FrameMutex.Unlock();

        m_FrameCondition.NotifyOne();
        m_IdleCondition.NotifyAll();

        // スレッド終了を待機
        if (m_Thread && m_Thread->Joinable())
        {
            m_Thread->Join();
        }

        m_Thread.reset();
        m_State.Store(static_cast<uint8_t>(RenderThreadState::Stopped), std::memory_order_release);
    }

    void RenderThread::Shutdown()
    {
        Stop();
        if (m_DebugDropRenderFrameInterval != 0)
        {
            NORVES_LOG_INFO("Rendering",
                            "stage=debug_drop_render_frames interval=%u dropped_frames=%llu",
                            m_DebugDropRenderFrameInterval,
                            static_cast<unsigned long long>(m_DebugDroppedRenderFrameCount));
        }
        m_Coordinator = nullptr;
    }

    bool RenderThread::TryDropPacketForDebug(FramePacket* packet)
    {
        if (m_DebugDropRenderFrameInterval == 0 || !packet || !m_Coordinator || packet->FrameNumber == 0 ||
            packet->FrameNumber % m_DebugDropRenderFrameInterval != 0 || packet->CaptureRequest.IsValid())
        {
            return false;
        }
        // NotifyNewFrame が未描画のパケットを新しいパケットで置き換えるときと同じく、描かずに再利用へ戻す。
        if (packet->CompareExchangeState(FramePacketState::Queued, FramePacketState::Recycling) ||
            packet->CompareExchangeState(FramePacketState::Ready, FramePacketState::Recycling))
        {
            packet->Clear();
            packet->SetState(FramePacketState::Empty);
        }
        else
        {
            m_Coordinator->ReleasePacket(packet);
        }
        ++m_DebugDroppedRenderFrameCount;
        return true;
    }

    bool RenderThread::TryAcquireAssetGpuFlushWindow()
    {
        if (!m_FrameMutex.TryLock())
        {
            return false;
        }

        const bool bRenderThreadIdle =
            m_bFrameComplete.Load(std::memory_order_acquire) &&
            !m_bNewFrameReady.Load(std::memory_order_acquire) &&
            m_CurrentPacket == nullptr;
        if (m_bAssetGpuFlushWindowReady && bRenderThreadIdle)
        {
            m_bAssetGpuFlushWindowReady = false;
            m_bReportAssetGpuFlushWindowResume = true;
            m_AssetGpuFlushWindowResumeId = m_AssetGpuFlushWindowId;
            m_AssetGpuFlushWindowResumeReadyFrames = m_AssetGpuFlushWindowReadyFrames;
            m_FrameMutex.Unlock();
            return true;
        }

        bool bNotifyRenderThread = false;
        if (!m_bAssetGpuFlushWindowReady && !m_bAssetGpuFlushWindowRequested)
        {
            m_bAssetGpuFlushWindowRequested = true;
            bNotifyRenderThread = true;
        }
        m_FrameMutex.Unlock();

        if (bNotifyRenderThread)
        {
            m_FrameCondition.NotifyOne();
        }
        return false;
    }

    void RenderThread::WaitForFrame()
    {
        // 実行中フレームがなく、かつ保留中フレームもない状態を待機する
        m_FrameMutex.Lock();
        m_IdleCondition.Wait(m_FrameMutex,
                             [this]()
                             {
                                 return ((m_bFrameComplete.Load(std::memory_order_acquire) &&
                                         !m_bNewFrameReady.Load(std::memory_order_acquire) &&
                                         m_CurrentPacket == nullptr &&
                                         !m_bAssetGpuFlushWindowRequested) ||
                                        m_bShouldExit.Load(std::memory_order_acquire));
                             });
        m_FrameMutex.Unlock();
    }

    void RenderThread::WaitForIdle()
    {
        WaitForFrame();
    }

    void RenderThread::NotifyNewFrame(FramePacket* packet)
    {
        m_FrameMutex.Lock();

        if (!m_bGameThreadPacingResolved)
        {
            m_bGameThreadPacing = ReadGameThreadPacingEnabled();
            m_bGameThreadPacingResolved = true;
            NORVES_LOG_INFO("Rendering", "stage=gt_pacing enabled=%d", m_bGameThreadPacing ? 1 : 0);
        }

        // 歩調合わせ: 前に渡したパケットを RenderThread が受け取るまで待つ。受け取りは RenderLoop が m_CurrentPacket を
        // 外して m_IdleCondition を起こす。停止・終了（致命的な失敗を含む）でも待ちを解く。
#if NORVES_ENABLE_STATS
        bool bMeasuredWait = false;
        std::chrono::high_resolution_clock::time_point waitStartTime;
#endif
        if (m_bGameThreadPacing && packet)
        {
#if NORVES_ENABLE_STATS
            bMeasuredWait = NorvesLib::Debug::StatsManager::Get().IsTraceActive();
            if (bMeasuredWait)
            {
                waitStartTime = std::chrono::high_resolution_clock::now();
            }
#endif
            m_IdleCondition.Wait(m_FrameMutex,
                                 [this, packet]()
                                 {
                                     return m_CurrentPacket == nullptr || m_CurrentPacket == packet ||
                                            m_bShouldExit.Load(std::memory_order_acquire) ||
                                            GetState() != RenderThreadState::Running;
                                 });
        }

        if (m_CurrentPacket && m_CurrentPacket != packet)
        {
            if (m_CurrentPacket->CompareExchangeState(FramePacketState::Queued,
                                                      FramePacketState::Recycling))
            {
                m_CurrentPacket->Clear();
                m_CurrentPacket->SetState(FramePacketState::Empty);
                ++m_DroppedPacketCount;
            }
        }

        if (packet)
        {
            packet->CompareExchangeState(FramePacketState::Ready, FramePacketState::Queued);
            ++m_SubmittedPacketCount;
        }

        m_CurrentPacket = packet;
        m_bAssetGpuFlushWindowReady = false;
        m_bNewFrameReady.Store(packet != nullptr, std::memory_order_release);
        m_bFrameComplete.Store(false, std::memory_order_release);
        m_FrameMutex.Unlock();

        m_FrameCondition.NotifyOne();

#if NORVES_ENABLE_STATS
        if (bMeasuredWait)
        {
            const float waitMs = std::chrono::duration<float, std::milli>(
                std::chrono::high_resolution_clock::now() - waitStartTime).count();
            NorvesLib::Debug::StatsManager::Get().RecordScope("GT.WaitRenderThread", "GameThread", waitMs);
        }
#endif
    }

    RenderThread::FramePacingStats RenderThread::GetFramePacingStats() const
    {
        FramePacingStats stats;
        stats.GameFrames = m_SubmittedPacketCount;
        stats.RenderFrames = m_PublishedFramesRendered.Load(std::memory_order_acquire);
        stats.Dropped = m_DroppedPacketCount;
        stats.bPacingEnabled = m_bGameThreadPacing;
        return stats;
    }

    void RenderThread::RenderLoop()
    {
        while (!m_bShouldExit.Load(std::memory_order_acquire))
        {
            // 新しいフレームの待機（受け取ったパケットの待ちを RT.WaitPacket に残す。rt の計測の外）
#if NORVES_ENABLE_STATS
            const auto waitPacketStartTime = std::chrono::high_resolution_clock::now();
#endif
            m_FrameMutex.Lock();
            m_FrameCondition.Wait(m_FrameMutex,
                                  [this]()
                                  {
                                      return m_bNewFrameReady.Load(std::memory_order_acquire) ||
                                             m_bAssetGpuFlushWindowRequested ||
                                             m_bShouldExit.Load(std::memory_order_acquire);
                                  });

            if (m_bShouldExit.Load(std::memory_order_acquire))
            {
                m_FrameMutex.Unlock();
                break;
            }

            FramePacket* packet = nullptr;
            bool bDrainAssetGpuFlushWindow = false;
            if (m_bNewFrameReady.Load(std::memory_order_acquire))
            {
                packet = m_CurrentPacket;
                m_CurrentPacket = nullptr;
                m_bNewFrameReady.Store(false, std::memory_order_release);
                if (packet)
                {
                    m_bFrameComplete.Store(false, std::memory_order_release);
                }
            }
            else if (m_bAssetGpuFlushWindowRequested)
            {
                bDrainAssetGpuFlushWindow = true;
            }
            m_FrameMutex.Unlock();
            if (packet)
            {
                // 歩調合わせで次のパケットを待っている GameThread を起こす。
                m_IdleCondition.NotifyAll();
            }
#if NORVES_ENABLE_STATS
            if (packet)
            {
                auto& waitStatsManager = NorvesLib::Debug::StatsManager::Get();
                if (waitStatsManager.IsTraceActive())
                {
                    const float waitPacketMs = std::chrono::duration<float, std::milli>(
                        std::chrono::high_resolution_clock::now() - waitPacketStartTime).count();
                    waitStatsManager.RecordScope("RT.WaitPacket", "RenderThread", waitPacketMs);
                }
            }
#endif

            if (bDrainAssetGpuFlushWindow)
            {
                Container::TSharedPtr<RHI::IDevice> device;
                if (m_Coordinator)
                {
                    device = m_Coordinator->GetDevice();
                }

                if (device)
                {
                    device->WaitIdle();
                }

                bool bWindowReady = false;
                uint64_t windowId = 0;
                uint64_t readyFrames = 0;
                m_FrameMutex.Lock();
                if (!m_bShouldExit.Load(std::memory_order_acquire) && device)
                {
                    m_bAssetGpuFlushWindowRequested = false;
                    m_bAssetGpuFlushWindowReady = true;
                    ++m_AssetGpuFlushWindowId;
                    m_AssetGpuFlushWindowReadyFrames = m_Stats.FramesRendered;
                    windowId = m_AssetGpuFlushWindowId;
                    readyFrames = m_AssetGpuFlushWindowReadyFrames;
                    bWindowReady = true;
                }
                else
                {
                    m_bAssetGpuFlushWindowRequested = false;
                }
                m_FrameMutex.Unlock();

                if (bWindowReady)
                {
                    NORVES_LOG_INFO(
                        "Rendering",
                        "stage=asset_gpu_flush_window_ready role=render_thread window_id=%llu frames_rendered=%llu success=1",
                        static_cast<unsigned long long>(windowId),
                        static_cast<unsigned long long>(readyFrames));
                }
                m_IdleCondition.NotifyAll();
                continue;
            }

            // 確認用の指定があれば、このパケットを描かずに捨てる（描画がゲームのフレームを飛ばした状態を作る）。
            if (TryDropPacketForDebug(packet))
            {
                packet = nullptr;
            }

            // レンダリング実行
            if (m_Coordinator && packet)
            {
                auto recyclePacket = [this](FramePacket* packetToRecycle)
                {
                    if (!packetToRecycle)
                    {
                        return;
                    }
                    if (packetToRecycle->CompareExchangeState(FramePacketState::Queued,
                                                               FramePacketState::Recycling) ||
                        packetToRecycle->CompareExchangeState(FramePacketState::Ready,
                                                               FramePacketState::Recycling))
                    {
                        packetToRecycle->Clear();
                        packetToRecycle->SetState(FramePacketState::Empty);
                        return;
                    }
                    m_Coordinator->ReleasePacket(packetToRecycle);
                };
                auto handleFatalRenderThreadFailure = [this, packet, &recyclePacket](
                    const std::exception* exception, const char* message)
                {
                    try
                    {
                        NORVES_LOG_ERROR("Rendering",
                                         "描画スレッドが処理されない例外で止まりました: %s",
                                         message);
                    }
                    catch (...)
                    {
                        // 診断ログを出せなくても、パケットの回収と致命的エラーの報告を続ける。
                    }
                    if (Engine::GEngine)
                    {
                        Engine::GEngine->ReportFatalError(exception, message);
                    }
                    m_bShouldExit.Store(true, std::memory_order_release);
                    recyclePacket(packet);

                    m_FrameMutex.Lock();
                    FramePacket* pendingPacket = m_CurrentPacket;
                    m_CurrentPacket = nullptr;
                    m_bNewFrameReady.Store(false, std::memory_order_release);
                    m_bFrameComplete.Store(true, std::memory_order_release);
                    m_bAssetGpuFlushWindowRequested = false;
                    m_bAssetGpuFlushWindowReady = false;
                    m_FrameMutex.Unlock();
                    recyclePacket(pendingPacket);
                    m_IdleCondition.NotifyAll();
                };

                try
                {
#if NORVES_ENABLE_STATS
                    auto& statsManager = NorvesLib::Debug::StatsManager::Get();
                    const bool bTraceActive = statsManager.IsTraceActive();
                    std::chrono::high_resolution_clock::time_point startTime;
                    if (bTraceActive)
                    {
                        startTime = std::chrono::high_resolution_clock::now();
                    }
#endif

                    if (m_RenderFrameTestHook)
                    {
                        m_RenderFrameTestHook(packet);
                    }

                    m_Coordinator->RenderFrame(packet);
                    // 描画完了後にパケットをEmpty状態に戻して再利用可能にする
                    {
                        NORVES_STAT_SCOPE_CATEGORY("RT.ReleasePacket", "RenderThread");
                        m_Coordinator->ReleasePacket(packet);
                    }

#if NORVES_ENABLE_STATS
                    // 統計を更新
                    m_Stats.FramesRendered++;
                    m_PublishedFramesRendered.Store(m_Stats.FramesRendered, std::memory_order_release);
                    if (bTraceActive)
                    {
                        auto endTime = std::chrono::high_resolution_clock::now();
                        float frameTime = std::chrono::duration<float, std::milli>(endTime - startTime).count();
                        m_Stats.FrameTimeMs = frameTime;
                        statsManager.SetRenderThreadTimeMs(frameTime);
                    }
#else
                    m_Stats.FramesRendered++;
                    m_PublishedFramesRendered.Store(m_Stats.FramesRendered, std::memory_order_release);
#endif

                    bool bReportResume = false;
                    uint64_t resumeWindowId = 0;
                    uint64_t resumeReadyFrames = 0;
                    m_FrameMutex.Lock();
                    if (m_bReportAssetGpuFlushWindowResume)
                    {
                        m_bReportAssetGpuFlushWindowResume = false;
                        resumeWindowId = m_AssetGpuFlushWindowResumeId;
                        resumeReadyFrames = m_AssetGpuFlushWindowResumeReadyFrames;
                        bReportResume = true;
                    }
                    m_FrameMutex.Unlock();

                    if (bReportResume)
                    {
                        NORVES_LOG_INFO(
                            "Rendering",
                            "stage=asset_gpu_flush_window_resumed role=render_thread window_id=%llu ready_frames=%llu frames_rendered=%llu success=1",
                            static_cast<unsigned long long>(resumeWindowId),
                            static_cast<unsigned long long>(resumeReadyFrames),
                            static_cast<unsigned long long>(m_Stats.FramesRendered));
                    }
                }
                catch (const std::exception& exception)
                {
                    handleFatalRenderThreadFailure(&exception, exception.what());
                }
                catch (...)
                {
                    handleFatalRenderThreadFailure(nullptr, "不明な例外");
                }
            }

            // フレーム完了を通知
            m_FrameMutex.Lock();
            m_bFrameComplete.Store(true, std::memory_order_release);
            m_FrameMutex.Unlock();

            m_IdleCondition.NotifyAll();
        }
    }

} // namespace NorvesLib::Core::Rendering
