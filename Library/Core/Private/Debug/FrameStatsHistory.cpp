#include "Debug/FrameStatsHistory.h"

#if NORVES_ENABLE_STATS

#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Debug
{
    using Core::Container::VariableArray;

    float FrameMsWithoutDiagnostics(float frameMs, float diagnosticOverheadMs)
    {
        return std::isfinite(diagnosticOverheadMs) && diagnosticOverheadMs > 0.0f
            ? frameMs - diagnosticOverheadMs : frameMs;
    }

    static void ResetFrameRecord(FrameStatsRecord& record, uint64_t frameNumber)
    {
        // パスの格納領域だけを再利用し、GPU 時間の受信と予算判定の印も初期値に戻す。
        record.Passes.clear();
        record = FrameStatsRecord{.FrameNumber = frameNumber, .Passes = std::move(record.Passes)};
    }

    void FrameStatsHistory::Reset()
    {
        for (FrameStatsRecord& record : m_Frames)
        {
            ResetFrameRecord(record, 0u);
        }
        m_NextIndex = 0u;
        m_Count = 0u;
        m_PassNames.clear();
        m_DroppedGPUTimingFrameCount = 0u;
        m_DroppedRenderFrameTimingCount = 0u;
    }

    uint32_t FrameStatsHistory::IndexFromNewest(uint32_t offset) const
    {
        return (m_NextIndex + StorageCapacity - 1u - offset) % StorageCapacity;
    }

    bool FrameStatsHistory::HasOpenFrame() const
    {
        return m_Count != 0u && !m_Frames[IndexFromNewest(0u)].bFrameMsValid;
    }

    FrameStatsRecord& FrameStatsHistory::PushFrame(uint64_t frameNumber)
    {
        // Tick の時刻が進まなかった場合も、確定済みの記録を押し出さない。
        if (!HasOpenFrame())
        {
            m_NextIndex = (m_NextIndex + 1u) % StorageCapacity;
            if (m_Count < StorageCapacity)
            {
                ++m_Count;
            }
        }

        FrameStatsRecord& record = m_Frames[IndexFromNewest(0u)];
        ResetFrameRecord(record, frameNumber);
        return record;
    }

    FrameStatsRecord* FrameStatsHistory::FindFrame(uint64_t frameNumber)
    {
        for (uint32_t offset = 0u; offset < GetCount(); ++offset)
        {
            FrameStatsRecord& record = m_Frames[IndexFromNewest(offset)];
            if (record.FrameNumber == frameNumber)
            {
                return &record;
            }
        }
        return nullptr;
    }

    FrameStatsRecord* FrameStatsHistory::FindByRenderFrame(uint64_t renderFrameNumber)
    {
        for (uint32_t offset = 0u; offset < GetCount(); ++offset)
        {
            FrameStatsRecord& record = m_Frames[IndexFromNewest(offset)];
            if (record.bHasRenderFrame && record.RenderFrameNumber == renderFrameNumber)
            {
                return &record;
            }
        }
        return nullptr;
    }

    FrameStatsRecord* FrameStatsHistory::GetNewest()
    {
        return m_Count == 0u ? nullptr : &m_Frames[IndexFromNewest(0u)];
    }

    uint32_t FrameStatsHistory::GetCount() const
    {
        // 最新の時間が確定した時点で、次の記録を開く前でも最古の 1 件を外す。
        return m_Count > FrameStatsHistoryCapacity && !HasOpenFrame() ? FrameStatsHistoryCapacity : m_Count;
    }

    FrameStatsRecord& FrameStatsHistory::GetFromOldest(uint32_t index)
    {
        return m_Frames[IndexFromNewest(GetCount() - 1u - index)];
    }

    const FrameStatsRecord& FrameStatsHistory::GetFromOldest(uint32_t index) const
    {
        return m_Frames[IndexFromNewest(GetCount() - 1u - index)];
    }

    uint32_t FrameStatsHistory::InternPassName(const char* name)
    {
        constexpr uint32_t MaxPassNames = 1024u;
        if (name == nullptr)
        {
            return UINT32_MAX;
        }

        for (uint32_t index = 0u; index < m_PassNames.size(); ++index)
        {
            if (m_PassNames[index] == name)
            {
                return index;
            }
        }

        if (m_PassNames.size() >= MaxPassNames)
        {
            if (!m_bWarnedPassNameLimit)
            {
                m_bWarnedPassNameLimit = true;
                NORVES_LOG_WARNING("Stats", "GPU パス名の登録数が上限の %u 件に達しました。新しいパスの時間は記録しません。", MaxPassNames);
            }
            return UINT32_MAX;
        }

        m_PassNames.emplace_back(name);
        return static_cast<uint32_t>(m_PassNames.size() - 1u);
    }

    const Core::Container::String* FrameStatsHistory::FindPassName(uint32_t nameIndex) const
    {
        return nameIndex < m_PassNames.size() ? &m_PassNames[nameIndex] : nullptr;
    }

    void FrameStatsHistory::AddPassSample(FrameStatsRecord& record, uint32_t nameIndex, float gpuMs)
    {
        if (nameIndex >= m_PassNames.size() || m_PassNames[nameIndex] == "FrameGPU" || !std::isfinite(gpuMs))
        {
            return;
        }

        for (FrameStatsPassSample& sample : record.Passes)
        {
            if (sample.NameIndex == nameIndex)
            {
                sample.GPUMs += gpuMs;
                return;
            }
        }
        record.Passes.push_back({nameIndex, gpuMs});
    }

    void FrameStatsHistory::AddDroppedCounts(uint64_t droppedGPUTimingFrames, uint64_t droppedRenderFrameTimings)
    {
        m_DroppedGPUTimingFrameCount += droppedGPUTimingFrames;
        m_DroppedRenderFrameTimingCount += droppedRenderFrameTimings;
    }

    template<typename TResult, typename TValue>
    static TResult ComputeNearestRankPercentiles(VariableArray<TValue>& values)
    {
        if (values.empty())
        {
            return {};
        }

        std::sort(values.begin(), values.end());
        const auto percentile = [&values](uint32_t percent)
        {
            // 順位を整数で切り上げてから、先頭を 0 とする添字に変換する。
            const size_t rank = (values.size() * percent + 99u) / 100u;
            return values[rank - 1u];
        };
        return {percentile(50u), percentile(95u), percentile(99u), static_cast<uint32_t>(values.size())};
    }

    FrameStatsPercentiles FrameStatsHistory::ComputePercentiles(VariableArray<float>& values)
    {
        values.erase(std::remove_if(values.begin(), values.end(), [](float value)
        {
            return !std::isfinite(value);
        }), values.end());
        return ComputeNearestRankPercentiles<FrameStatsPercentiles>(values);
    }

    void FrameStatsHistory::BuildSnapshot(FrameStatsHistorySnapshot& outSnapshot) const
    {
        const uint32_t completedCount = GetCount() - (HasOpenFrame() ? 1u : 0u);
        outSnapshot.Frames.resize(completedCount);
        outSnapshot.PassNames = m_PassNames;
        outSnapshot.DroppedGPUTimingFrameCount = m_DroppedGPUTimingFrameCount;
        outSnapshot.DroppedRenderFrameTimingCount = m_DroppedRenderFrameTimingCount;

        VariableArray<float> frameMs;
        VariableArray<float> gameThreadMs;
        VariableArray<float> renderThreadMs;
        VariableArray<float> gpuMs;
        VariableArray<uint64_t> drawCallCounts;
        VariableArray<uint64_t> videoMemoryUsedBytes;
        VariableArray<VariableArray<float>> passTimes(m_PassNames.size());
        frameMs.reserve(completedCount);
        gameThreadMs.reserve(completedCount);
        renderThreadMs.reserve(completedCount);
        gpuMs.reserve(completedCount);
        drawCallCounts.reserve(completedCount);
        videoMemoryUsedBytes.reserve(completedCount);

        for (uint32_t index = 0u; index < completedCount; ++index)
        {
            const FrameStatsRecord& record = GetFromOldest(index);
            outSnapshot.Frames[index] = record;
            if ((record.Flags & FrameStatsFlags::SuppressMask) != 0u)
            {
                continue;
            }

            if (std::isfinite(record.FrameMs))
            {
                const float adjustedMs = FrameMsWithoutDiagnostics(record.FrameMs, record.DiagnosticOverheadMs);
                frameMs.push_back(std::max(adjustedMs, 0.0f));
            }
            if (record.bGameThreadMsValid)
            {
                gameThreadMs.push_back(record.GameThreadMs);
            }
            if (record.bRenderThreadMsValid)
            {
                renderThreadMs.push_back(record.RenderThreadMs);
                drawCallCounts.push_back(record.DrawCallCount);
            }
            if (record.bVideoMemoryValid)
            {
                videoMemoryUsedBytes.push_back(record.VideoMemoryUsedBytes);
            }
            if (record.bGPUMsValid)
            {
                gpuMs.push_back(record.GPUMs);
            }
            // パスごとの標本は、フレーム全体の計測結果とは独立して届く。
            for (const FrameStatsPassSample& sample : record.Passes)
            {
                if (sample.NameIndex < passTimes.size())
                {
                    passTimes[sample.NameIndex].push_back(sample.GPUMs);
                }
            }
        }

        outSnapshot.FrameMs = ComputePercentiles(frameMs);
        outSnapshot.GameThreadMs = ComputePercentiles(gameThreadMs);
        outSnapshot.RenderThreadMs = ComputePercentiles(renderThreadMs);
        outSnapshot.GPUMs = ComputePercentiles(gpuMs);
        outSnapshot.DrawCallCount = ComputeNearestRankPercentiles<FrameStatsCountPercentiles>(drawCallCounts);
        outSnapshot.VideoMemoryUsedBytes = ComputeNearestRankPercentiles<FrameStatsCountPercentiles>(videoMemoryUsedBytes);
        outSnapshot.Passes.clear();
        for (size_t index = 0u; index < passTimes.size(); ++index)
        {
            const FrameStatsPercentiles times = ComputePercentiles(passTimes[index]);
            if (times.SampleCount > 0u)
            {
                outSnapshot.Passes.push_back({m_PassNames[index], times});
            }
        }
        std::sort(outSnapshot.Passes.begin(), outSnapshot.Passes.end(),
                  [](const FrameStatsPassSummary& left, const FrameStatsPassSummary& right)
        {
            return left.GPUMs.P95 > right.GPUMs.P95;
        });
    }
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS
