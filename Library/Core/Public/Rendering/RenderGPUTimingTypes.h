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

    // RenderThread が描き終えた 1 フレームの CPU 側の値を GameThread の履歴へ渡す。
    struct RenderFrameCPUTiming
    {
        uint64_t FrameNumber = 0u;   // RenderPassGPUTiming と同じ描画パケットのフレーム番号
        float RenderThreadMs = 0.0f; // RenderFrame の入口から末尾までの時間（パケットの返却を除く）
        uint32_t DrawCallCount = 0u; // 統計のスナップショットと同じ描画呼び出し回数
    };

    namespace Detail
    {
#if NORVES_ENABLE_STATS
        // RenderThread 専用。描画パケットの番号順に登録し、リストごとに届く時期が違っても先頭から取り出す。
        class PendingGPUTimestampFrames
        {
        public:
            void RegisterList(uint64_t frameNumber, uint32_t listIndex)
            {
                if (m_Frames.empty() || m_Frames.back().FrameNumber != frameNumber)
                {
                    m_Frames.emplace_back().FrameNumber = frameNumber;
                }
                // リストの番号は作り直すまで変わらない。記録したものだけを提出順に並べる。
                Frame& frame = m_Frames.back();
                frame.ListIndices.push_back(listIndex);
                frame.PerListResults.emplace_back();
            }

            void Collect(uint32_t listIndex, Container::VariableArray<RHI::GPUTimestampResult>& results)
            {
                for (Frame& frame : m_Frames)
                {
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

            bool TryPopCompleted(uint64_t currentFrameNumber,
                                 Container::VariableArray<RHI::GPUTimestampResult>& outResults,
                                 uint64_t& droppedFrameCount)
            {
                while (!m_Frames.empty())
                {
                    const Frame& frame = m_Frames.front();
                    const auto& lists = frame.PerListResults;
                    const bool bComplete = std::all_of(lists.begin(), lists.end(), [](const auto& slot)
                    {
                        return !slot.empty();
                    });
                    if (bComplete)
                    {
                        RHI::MergeGPUTimestampResultsAcrossCommandLists(
                            lists.data(), static_cast<uint32_t>(lists.size()), outResults);
                        m_Frames.pop_front();
                        return true;
                    }
                    if (currentFrameNumber <= frame.FrameNumber ||
                        currentFrameNumber - frame.FrameNumber < MaximumWaitFrames)
                    {
                        break;
                    }
                    ++droppedFrameCount;
                    m_Frames.pop_front();
                }
                return false;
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
                Container::VariableArray<uint32_t> ListIndices;
                Container::VariableArray<Container::VariableArray<RHI::GPUTimestampResult>> PerListResults;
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
                }
            }

            bool Consume(Container::VariableArray<RenderPassGPUTiming>& outTimings,
                         uint64_t& outDroppedFrameCount)
            {
                Thread::ScopedLock lock(m_Mutex);
                outTimings = m_Timings;
                outDroppedFrameCount = m_DroppedFrameCount;
                m_Timings.clear();
                m_DroppedFrameCount = 0u;
                return !outTimings.empty() || outDroppedFrameCount > 0u;
            }

            void Clear()
            {
                Thread::ScopedLock lock(m_Mutex);
                m_Timings.clear();
                m_DroppedFrameCount = 0u;
            }

        private:
            Thread::Mutex m_Mutex;
            Container::VariableArray<RenderPassGPUTiming> m_Timings;
            uint64_t m_DroppedFrameCount = 0u;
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
