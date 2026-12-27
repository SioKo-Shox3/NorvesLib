#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "Thread/Mutex.h"
#if NORVES_ENABLE_STATS
#include "Container/Deque.h"
#include "RHI/GPUTimestamp.h"
#include <algorithm>
#endif

#include <cstdint>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    inline constexpr uint32_t MaximumPublishedGPUTimingSamples = 4096u;

    struct RenderPassGPUTiming
    {
        uint64_t FrameNumber = 0u;
        Container::String PassName;
        float DurationMs = 0.0f;
        bool bValid = false;
    };

#if NORVES_ENABLE_STATS
    struct GPUTimingOverflowDrop
    {
        uint64_t FrameCount = 0u;        // 前回の回収後に Mailbox が区間数の上限を超えて外したフレーム数
        uint64_t NewestFrameNumber = 0u; // 外したフレームのうち最も新しい番号。FrameCount が 0 のときは使わない
    };
#endif

    // RenderThread が描き終えた 1 フレームの CPU 側の値を GameThread の履歴へ渡す。
    struct RenderFrameCPUTiming
    {
        uint64_t FrameNumber = 0u;   // RenderPassGPUTiming と同じ描画パケットのフレーム番号
        float RenderThreadMs = 0.0f; // RenderFrame の入口から末尾までの時間（パケットの返却を除く）
        uint32_t DrawCallCount = 0u; // 統計のスナップショットと同じ描画呼び出し回数
#if NORVES_ENABLE_STATS
        uint64_t TransientPoolBytes = 0u; // 貸し出し分を戻した後の一時プールの使用量（バイト）
#endif
    };

    namespace Detail
    {
#if NORVES_ENABLE_STATS
        // RenderThread 専用。描画パケットの番号順に登録し、リストごとに届く時期が違っても先頭から取り出す。
        class PendingGPUTimestampFrames
        {
        public:
            void RegisterList(uint64_t frameNumber, uint32_t listIndex, bool bRecordedScopes)
            {
                if (m_Frames.empty() || m_Frames.back().FrameNumber != frameNumber)
                {
                    m_Frames.emplace_back().FrameNumber = frameNumber;
                }
                // 提出順に全リストを登録し、区間を記録できなかったリストがあればフレーム全体を公開しない。
                Frame& frame = m_Frames.back();
                frame.bDiscard = frame.bDiscard || !bRecordedScopes;
                frame.ListIndices.push_back(listIndex);
                frame.PerListResults.emplace_back();
            }

            void Collect(uint32_t listIndex, Container::VariableArray<RHI::GPUTimestampResult>& results)
            {
                for (Frame& frame : m_Frames)
                {
                    if (frame.bDiscard)
                    {
                        continue;
                    }
                    const auto list = std::find(frame.ListIndices.begin(), frame.ListIndices.end(), listIndex);
                    if (list == frame.ListIndices.end())
                    {
                        continue;
                    }
                    auto& slot = frame.PerListResults[list - frame.ListIndices.begin()];
                    if (!slot.empty())
                    {
                        continue;
                    }
                    // 1 リストの同じフレームの区間は一緒に届く。読み出しに失敗した無効な区間も到着済みとする。
                    for (auto& result : results)
                    {
                        if (result.FrameNumber == frame.FrameNumber)
                        {
                            slot.push_back(std::move(result));
                        }
                    }
                }
            }

            uint64_t DropExpired(uint64_t currentFrameNumber)
            {
                const auto previousCount = m_Frames.size();
                const auto newEnd = std::remove_if(m_Frames.begin(), m_Frames.end(), [currentFrameNumber](const Frame& frame)
                {
                    // 期限内にそろい、前のフレームを待っているだけの結果は残す。
                    return currentFrameNumber >= frame.FrameNumber &&
                           currentFrameNumber - frame.FrameNumber >= MaximumWaitFrames &&
                           !frame.IsComplete();
                });
                m_Frames.erase(newEnd, m_Frames.end());
                return previousCount - m_Frames.size();
            }

            bool TryPopCompleted(Container::VariableArray<RHI::GPUTimestampResult>& outResults,
                                 uint64_t& droppedFrameCount)
            {
                while (!m_Frames.empty() && m_Frames.front().bDiscard)
                {
                    m_Frames.pop_front();
                    ++droppedFrameCount;
                }
                if (m_Frames.empty() || !m_Frames.front().IsComplete())
                {
                    return false;
                }
                const auto& lists = m_Frames.front().PerListResults;
                RHI::MergeGPUTimestampResultsAcrossCommandLists(
                    lists.data(), static_cast<uint32_t>(lists.size()), outResults);
                m_Frames.pop_front();
                return true;
            }

            void Clear()
            {
                m_Frames.clear();
            }

        private:
            static constexpr uint64_t MaximumWaitFrames = 8u;
            struct Frame
            {
                uint64_t FrameNumber = 0u;
                bool bDiscard = false;
                Container::VariableArray<uint32_t> ListIndices;
                Container::VariableArray<Container::VariableArray<RHI::GPUTimestampResult>> PerListResults;

                bool IsComplete() const
                {
                    return std::all_of(PerListResults.begin(), PerListResults.end(), [](const auto& slot)
                    {
                        return !slot.empty();
                    });
                }
            };
            Container::Deque<Frame> m_Frames;
        };
#endif

        class GPUTimingMailbox
        {
        public:
            void Append(const Container::VariableArray<RenderPassGPUTiming>& timings,
                        uint64_t droppedFrameCount = 0u)
            {
                Thread::ScopedLock lock(m_Mutex);
                m_DroppedFrameCount += droppedFrameCount;
                for (const RenderPassGPUTiming& timing : timings)
                {
                    m_Timings.push_back(timing);
                }

                while (m_Timings.size() > MaximumPublishedGPUTimingSamples)
                {
                    uint64_t oldestFrameNumber = m_Timings.front().FrameNumber;
                    for (const RenderPassGPUTiming& timing : m_Timings)
                    {
                        if (timing.FrameNumber < oldestFrameNumber)
                        {
                            oldestFrameNumber = timing.FrameNumber;
                        }
                    }

                    auto destination = m_Timings.begin();
                    for (auto timing = m_Timings.begin(); timing != m_Timings.end(); ++timing)
                    {
                        if (timing->FrameNumber != oldestFrameNumber)
                        {
                            if (destination != timing)
                            {
                                *destination = std::move(*timing);
                            }
                            ++destination;
                        }
                    }
                    m_Timings.erase(destination, m_Timings.end());
                    ++m_DroppedFrameCount;
#if NORVES_ENABLE_STATS
                    ++m_OverflowDrop.FrameCount;
                    m_OverflowDrop.NewestFrameNumber = std::max(m_OverflowDrop.NewestFrameNumber, oldestFrameNumber);
#endif
                }
            }

            bool Consume(Container::VariableArray<RenderPassGPUTiming>& outTimings,
                         uint64_t& outDroppedFrameCount)
            {
                Thread::ScopedLock lock(m_Mutex);
                return ConsumeLocked(outTimings, outDroppedFrameCount);
            }

#if NORVES_ENABLE_STATS
            bool Consume(Container::VariableArray<RenderPassGPUTiming>& outTimings,
                         uint64_t& outDroppedFrameCount, GPUTimingOverflowDrop& outOverflowDrop)
            {
                Thread::ScopedLock lock(m_Mutex);
                outOverflowDrop = m_OverflowDrop;
                return ConsumeLocked(outTimings, outDroppedFrameCount);
            }
#endif

            void Clear()
            {
                Thread::ScopedLock lock(m_Mutex);
                ClearLocked();
            }

        private:
            bool ConsumeLocked(Container::VariableArray<RenderPassGPUTiming>& outTimings,
                               uint64_t& outDroppedFrameCount)
            {
                outTimings = m_Timings;
                outDroppedFrameCount = m_DroppedFrameCount;
                ClearLocked();
                return !outTimings.empty() || outDroppedFrameCount > 0u;
            }

            void ClearLocked()
            {
                m_Timings.clear();
                m_DroppedFrameCount = 0u;
#if NORVES_ENABLE_STATS
                m_OverflowDrop = {};
#endif
            }

            Thread::Mutex m_Mutex;
            Container::VariableArray<RenderPassGPUTiming> m_Timings;
            uint64_t m_DroppedFrameCount = 0u;
#if NORVES_ENABLE_STATS
            GPUTimingOverflowDrop m_OverflowDrop;
#endif
        };

        class RenderFrameCPUTimingMailbox
        {
        public:
            void Append(const RenderFrameCPUTiming& timing)
            {
                Thread::ScopedLock lock(m_Mutex);
                if (m_Timings.size() == MaximumFrameCount)
                {
                    m_Timings.erase(m_Timings.begin());
                    ++m_DroppedCount;
                }
                m_Timings.push_back(timing);
            }

            bool Consume(Container::VariableArray<RenderFrameCPUTiming>& outTimings,
                         uint64_t& outDroppedCount)
            {
                Thread::ScopedLock lock(m_Mutex);
                outTimings = m_Timings;
                outDroppedCount = m_DroppedCount;
                m_Timings.clear();
                m_DroppedCount = 0u;
                return !outTimings.empty() || outDroppedCount > 0u;
            }

            void Clear()
            {
                Thread::ScopedLock lock(m_Mutex);
                m_Timings.clear();
                m_DroppedCount = 0u;
            }

        private:
            static constexpr uint32_t MaximumFrameCount = 1024u;
            Thread::Mutex m_Mutex;
            Container::VariableArray<RenderFrameCPUTiming> m_Timings;
            uint64_t m_DroppedCount = 0u;
        };
    } // namespace Detail
} // namespace NorvesLib::Core::Rendering
