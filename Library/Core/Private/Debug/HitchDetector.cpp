#include "Debug/HitchDetector.h"

#if NORVES_ENABLE_STATS

#include "Asset/AssetFileReader.h"
#include "Debug/ChromeTraceWriter.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <limits>
#include <numeric>
#include <utility>

namespace NorvesLib::Debug
{
    namespace
    {
        /** @brief 中央値に使う標本数の上限 */
        constexpr uint32_t MaxWindowFrames = 600u;
        /** @brief 設定ファイルの読み込み上限（バイト） */
        constexpr size_t MaxSettingsBytes = 64u * 1024u;

        /** @brief 設定を適用できなかった理由を警告し、指定された文字列にも追記する */
        void WarnSetting(Core::Container::String* outError, const char* reason)
        {
            NORVES_LOG_WARNING("Stats", "perf_budget.json の設定を適用できません。%s", reason);
            if (outError)
            {
                if (!outError->empty())
                {
                    *outError += '\n';
                }
                *outError += reason;
            }
        }

        /** @brief 項目が指定されていれば、正の有限値として保持できる場合だけ更新する */
        void ReadPositive(Core::JsonValue value, float& target, const char* key, Core::Container::String* outError)
        {
            if (!value.IsValid() || value.IsNull())
            {
                return;
            }

            const double number = value.AsNumber();
            if (value.IsNumber() && number > 0.0 && number <= std::numeric_limits<float>::max() &&
                static_cast<float>(number) > 0.0f)
            {
                target = static_cast<float>(number);
                return;
            }

            Core::Container::String reason(key);
            reason += " には正の有限値を指定してください。";
            WarnSetting(outError, reason.c_str());
        }

        /** @brief フレーム数が指定されていれば、範囲内の整数の場合だけ更新する */
        void ReadFrameCount(Core::JsonValue value, uint32_t& target, uint32_t minimum, uint32_t maximum,
                            const char* reason, Core::Container::String* outError)
        {
            if (!value.IsValid() || value.IsNull())
            {
                return;
            }
            if (!value.IsIntegerLiteral() || value.AsNumber() < minimum || value.AsNumber() > maximum)
            {
                WarnSetting(outError, reason);
                return;
            }
            target = value.AsUInt32();
        }

        /** @brief 空でないリングの写しから中央の値を選び、偶数件なら中央の 2 値を平均する */
        float ComputeMedian(const Core::Container::VariableArray<float>& window)
        {
            float samples[MaxWindowFrames];
            std::copy_n(window.data(), window.size(), samples);
            float* middle = samples + window.size() / 2u;
            std::nth_element(samples, middle, samples + window.size());
            if (window.size() % 2u != 0u)
            {
                return *middle;
            }
            return std::midpoint(*std::max_element(samples, middle), *middle);
        }
    } // namespace

    bool ParseHitchDetectorSettings(const char* utf8, size_t length, HitchDetectorSettings& inOutSettings,
                                    Core::Container::String* outError)
    {
        if (!utf8 || length == 0u || length > MaxSettingsBytes)
        {
            WarnSetting(outError, "入力が空か、64 KB を超えています。");
            return false;
        }

        Core::Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(utf8), length};
        if (bytes.size() >= 3u && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = bytes.subspan(3u);
        }

        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document) || !document.GetRoot().IsObject())
        {
            WarnSetting(outError, "UTF-8 の JSON オブジェクトを指定してください。");
            return false;
        }

        const auto root = document.GetRoot();
        const auto budget = root.FindMember("frame_ms");
        if (!budget.IsValid() || budget.IsNull())
        {
            inOutSettings.FrameBudgetMs = 0.0f;
        }
        else
        {
            ReadPositive(budget, inOutSettings.FrameBudgetMs, "frame_ms", outError);
        }

        const auto hitch = root.FindMember("hitch");
        if (!hitch.IsValid() || hitch.IsNull())
        {
            return true;
        }
        if (!hitch.IsObject())
        {
            WarnSetting(outError, "hitch にはオブジェクトを指定してください。");
            return true;
        }

        ReadPositive(hitch.FindMember("median_scale"), inOutSettings.MedianScale, "hitch.median_scale", outError);
        ReadPositive(hitch.FindMember("budget_scale"), inOutSettings.BudgetScale, "hitch.budget_scale", outError);
        ReadPositive(hitch.FindMember("min_ms"), inOutSettings.MinimumMs, "hitch.min_ms", outError);
        ReadFrameCount(hitch.FindMember("window_frames"), inOutSettings.WindowFrames, 1u, MaxWindowFrames,
                       "hitch.window_frames には 1～600 の整数を指定してください。", outError);
        ReadFrameCount(hitch.FindMember("startup_frames"), inOutSettings.StartupFrames, 0u, 100000u,
                       "hitch.startup_frames には 0～100000 の整数を指定してください。", outError);
        return true;
    }

    bool LoadHitchDetectorSettings(HitchDetectorSettings& inOutSettings)
    {
        Core::Asset::AssetReadRequest request;
        request.InputPath = "Config/perf_budget.json";
        request.bAllowAbsolutePath = false;
        request.MaxReadBytes = MaxSettingsBytes;
        const auto asset = Core::Asset::AssetFileReader{}.Read(request);
        if (asset.Status == Core::Asset::AssetReadStatus::FileNotFound)
        {
            static Thread::Atomic<bool> bReportedMissing{false};
            if (!bReportedMissing.Exchange(true))
            {
                NORVES_LOG_INFO("Stats", "Config/perf_budget.json がないため、現在のヒッチ判定設定を使います。");
            }
            return false;
        }
        if (!asset.Succeeded())
        {
            NORVES_LOG_WARNING("Stats", "Config/perf_budget.json を読み込めませんでした。読み込み上限は 64 KB です。");
            return false;
        }
        return ParseHitchDetectorSettings(reinterpret_cast<const char*>(asset.Blob.GetData()),
                                          asset.Blob.GetSize(), inOutSettings);
    }

    void HitchDetector::Configure(const HitchDetectorSettings& settings)
    {
        m_Settings = settings;
        m_Settings.WindowFrames = std::clamp(settings.WindowFrames, 1u, MaxWindowFrames);
        Reset();
    }

    const HitchDetectorSettings& HitchDetector::GetSettings() const
    {
        return m_Settings;
    }

    void HitchDetector::Reset()
    {
        m_Window.clear();
        m_NextIndex = 0u;
        m_HitchCount = 0u;
        m_EvaluatedFrameCount = 0u;
    }

    HitchEvaluation HitchDetector::Evaluate(const HitchFrameInput& frame)
    {
        HitchEvaluation result;
        const float frameMs = FrameMsWithoutDiagnostics(frame.FrameMs, frame.DiagnosticOverheadMs);
        if (!std::isfinite(frameMs) || frameMs <= 0.0f)
        {
            return result;
        }

        result.bEvaluated = true;
        ++m_EvaluatedFrameCount;

        // 起動直後でも、ロード中などの値は中央値に含めない。
        constexpr uint32_t excludeFromWindow = FrameStatsFlags::SuppressLoading | FrameStatsFlags::SuppressExplicit;
        if ((frame.Flags & excludeFromWindow) != 0u)
        {
            result.bSuppressed = true;
            return result;
        }

        result.bSuppressed = m_EvaluatedFrameCount <= m_Settings.StartupFrames ||
                             (frame.Flags & FrameStatsFlags::SuppressStartup) != 0u;
        if (!result.bSuppressed && !m_Window.empty())
        {
            result.BaselineMedianMs = ComputeMedian(m_Window);
            const float budgetMs = m_Settings.FrameBudgetMs > 0.0f ? m_Settings.BudgetScale * m_Settings.FrameBudgetMs : 0.0f;
            result.ThresholdMs = std::max({m_Settings.MedianScale * result.BaselineMedianMs, budgetMs, m_Settings.MinimumMs});
            result.bHitch = frameMs > result.ThresholdMs;
            if (result.bHitch)
            {
                ++m_HitchCount;
            }
        }

        if (m_Window.size() < m_Settings.WindowFrames)
        {
            m_Window.reserve(m_Settings.WindowFrames);
            m_Window.push_back(frameMs);
        }
        else
        {
            m_Window[m_NextIndex] = frameMs;
            m_NextIndex = (m_NextIndex + 1u) % m_Settings.WindowFrames;
        }
        return result;
    }

    uint64_t HitchDetector::GetHitchCount() const
    {
        return m_HitchCount;
    }

    uint64_t HitchDetector::GetEvaluatedFrameCount() const
    {
        return m_EvaluatedFrameCount;
    }

    void CollectTopHitchScopes(const FrameTimelineSnapshot& snapshot, uint64_t frameNumber, uint32_t maxCount,
                               Core::Container::VariableArray<HitchScopeTime>& out)
    {
        out.clear();
        if (maxCount == 0u || snapshot.TicksPerSecond <= 0)
        {
            return;
        }

        struct ActiveScope
        {
            const FrameTimelineEvent* Event;
            uint64_t SelfTicks;
        };

        // 名前は集計中だけ元の写しを参照する。親子のフレーム番号が違っても入れ子の関係は保つ。
        Core::Container::Map<Core::Container::StringView, uint64_t> totals;
        Core::Container::VariableArray<ActiveScope> stack;
        const auto finishScope = [&]()
        {
            const ActiveScope& scope = stack.back();
            if (scope.Event->FrameNumber == frameNumber)
            {
                totals[scope.Event->Name] += scope.SelfTicks;
            }
            stack.pop_back();
        };

        for (const auto& thread : snapshot.Threads)
        {
            for (const auto& event : thread.Events)
            {
                while (!stack.empty() && stack.back().Event->EndTicks <= event.StartTicks)
                {
                    finishScope();
                }

                const int64_t end = std::max(event.StartTicks, event.EndTicks);
                if (!stack.empty())
                {
                    // 直下の子が始まるたびに、親の終わりまでの分だけを一度引く。
                    ActiveScope& parent = stack.back();
                    const int64_t overlapEnd = std::min(end, parent.Event->EndTicks);
                    const uint64_t overlap = static_cast<uint64_t>(overlapEnd) - static_cast<uint64_t>(event.StartTicks);
                    parent.SelfTicks -= std::min(parent.SelfTicks, overlap);
                }
                stack.push_back({&event, static_cast<uint64_t>(end) - static_cast<uint64_t>(event.StartTicks)});
            }
            while (!stack.empty())
            {
                finishScope();
            }
        }

        // 先に合計を比較し、上位に入った名前だけをコピーする。
        struct ScopeTotal
        {
            Core::Container::StringView Name;
            uint64_t Ticks;
        };
        Core::Container::VariableArray<ScopeTotal> ranked;
        ranked.reserve(totals.size());
        for (const auto& [name, ticks] : totals)
        {
            ranked.push_back({name, ticks});
        }
        const size_t count = std::min<size_t>(maxCount, ranked.size());
        std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(), [](const ScopeTotal& a, const ScopeTotal& b)
        {
            return a.Ticks == b.Ticks ? a.Name < b.Name : a.Ticks > b.Ticks;
        });

        const double msPerTick = 1000.0 / static_cast<double>(snapshot.TicksPerSecond);
        out.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            out.push_back({ranked[i].Name.data(), static_cast<float>(static_cast<double>(ranked[i].Ticks) * msPerTick)});
        }
    }

    void FilterFrameTimelineSnapshot(FrameTimelineSnapshot& inOutSnapshot, uint64_t firstFrame, uint64_t lastFrame)
    {
        auto& snapshot = inOutSnapshot;
        snapshot.FirstFrame = snapshot.LastFrame = 0u;
        snapshot.RangeBeginTicks = snapshot.RangeEndTicks = 0;
        bool bHasRecord = false;
        const auto include = [&](uint64_t frame, int64_t begin, int64_t end)
        {
            snapshot.FirstFrame = bHasRecord ? std::min(snapshot.FirstFrame, frame) : frame;
            snapshot.LastFrame = bHasRecord ? std::max(snapshot.LastFrame, frame) : frame;
            snapshot.RangeBeginTicks = bHasRecord ? std::min(snapshot.RangeBeginTicks, begin) : begin;
            snapshot.RangeEndTicks = bHasRecord ? std::max(snapshot.RangeEndTicks, end) : end;
            bHasRecord = true;
        };
        const auto filter = [firstFrame, lastFrame](auto& records)
        {
            records.erase(std::remove_if(records.begin(), records.end(), [=](const auto& record)
            {
                return record.FrameNumber < firstFrame || record.FrameNumber > lastFrame;
            }), records.end());
        };

        for (auto& thread : snapshot.Threads)
        {
            filter(thread.Events);
            for (const auto& event : thread.Events)
            {
                include(event.FrameNumber, event.StartTicks, event.EndTicks);
            }
        }
        filter(snapshot.Frames);
        for (const auto& marker : snapshot.Frames)
        {
            include(marker.FrameNumber, marker.BeginTicks, marker.BeginTicks);
        }

        // 読み戻しは後のフレームにずれるので、時刻の範囲には送信時刻だけを使う。
        filter(snapshot.GPUSubmits);
        Core::Container::UnorderedSet<uint64_t> submitted;
        for (const auto& submit : snapshot.GPUSubmits)
        {
            include(submit.FrameNumber, submit.Ticks, submit.Ticks);
            submitted.insert(submit.GPUFrameNumber);
        }
        auto& samples = snapshot.GPUSamples;
        samples.erase(std::remove_if(samples.begin(), samples.end(), [&](const FrameTimelineGPUSample& sample)
        {
            return !submitted.contains(sample.GPUFrameNumber);
        }), samples.end());
    }

    void LogHitchReport(const HitchReport& report)
    {
        Core::Container::StringBuilder message(512u);
        message.AppendFormat("ヒッチを検出しました。フレーム %llu が %.1f ms（閾値 %.1f ms・直近の中央値 %.1f ms）。",
                             static_cast<unsigned long long>(report.FrameNumber), report.FrameMs, report.ThresholdMs,
                             report.BaselineMedianMs);
        const auto appendTime = [&](const char* name, float ms, bool bValid)
        {
            message.Append(name);
            if (bValid)
            {
                message.AppendFormat(" %.1f ms", ms);
            }
            else
            {
                message.Append(" 未着");
            }
        };
        appendTime("GT", report.GameThreadMs, report.bGameThreadMsValid);
        appendTime("・RT", report.RenderThreadMs, report.bRenderThreadMsValid);
        appendTime("・GPU", report.GPUMs, report.bGPUMsValid);

        if (report.TopScopes.empty())
        {
            message.Append("。区間なし");
        }
        else
        {
            message.Append("。上位の区間は ");
            for (size_t i = 0; i < std::min<size_t>(5u, report.TopScopes.size()); ++i)
            {
                const auto& scope = report.TopScopes[i];
                if (i != 0u)
                {
                    message.Append("、");
                }
                message.Append(scope.Name).AppendFormat(" %.1f ms", scope.SelfMs);
            }
            message.Append("。支配的な区間は ").Append(report.TopScopes.front().Name);
        }

        message.Append("。最も長い GPU のパスは ");
        if (report.TopGPUPassName.empty())
        {
            message.Append("未着");
        }
        else
        {
            message.Append(report.TopGPUPassName).AppendFormat(" %.1f ms", report.TopGPUPassMs);
        }

        const bool bStreaming = (report.Flags & FrameStatsFlags::LabelStreaming) != 0u;
        const bool bSkeletal = (report.Flags & FrameStatsFlags::LabelSkeletalPending) != 0u;
        message.Append("。ラベルは ");
        if (bStreaming)
        {
            message.Append("ストリーミング中");
        }
        if (bSkeletal)
        {
            if (bStreaming)
            {
                message.Append("、");
            }
            message.Append("スケルタルアセットの読み込み待ち");
        }
        if (!bStreaming && !bSkeletal)
        {
            message.Append("なし");
        }
        message.Append("。書き出し先は ").Append(report.DumpPath.empty() ? "なし" : report.DumpPath.c_str());
        NORVES_LOG_WARNING("Stats", "%s", message.ToString().c_str());
    }

    HitchDumpWriter::~HitchDumpWriter()
    {
        Stop();
    }

    bool HitchDumpWriter::Start(const Core::Container::String& directory)
    {
        Thread::ScopedLock lifecycle(m_LifecycleMutex);
        Thread::ScopedLock lock(m_Mutex);
        if (m_bRunning)
        {
            return true;
        }
        if (directory.empty())
        {
            return false;
        }

        m_Directory = directory;
        std::replace(m_Directory.begin(), m_Directory.end(), '\\', '/');
        while (!m_Directory.empty() && m_Directory.back() == '/')
        {
            m_Directory.pop_back();
        }
        m_Directory += '/';

        try
        {
            m_Thread.Start([this]()
            {
                Run();
            });
        }
        catch (const std::exception& error)
        {
            NORVES_LOG_WARNING("Stats", "ヒッチの書き出し用スレッドを起動できません。%s", error.what());
            return false;
        }
        m_bRunning = true;
        m_bWarnedFull = false;
        m_Thread.SetName("HitchDumpWriter");
        return true;
    }

    void HitchDumpWriter::Stop()
    {
        Thread::ScopedLock lifecycle(m_LifecycleMutex);
        {
            Thread::ScopedLock lock(m_Mutex);
            if (!m_bRunning)
            {
                return;
            }
            m_bRunning = false;
        }
        m_Wake.NotifyOne();
        m_SpaceAvailable.NotifyAll();
        m_Thread.Join();
    }

    bool HitchDumpWriter::IsRunning() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_bRunning;
    }

    bool HitchDumpWriter::Enqueue(uint64_t frameNumber, FrameTimelineSnapshot&& snapshot, Core::Container::String* outPath,
                                  bool bWaitForSpace)
    {
        if (outPath)
        {
            outPath->clear();
        }

        DumpRequest request{frameNumber, std::move(snapshot), {}};
        bool bFull = false;
        {
            Thread::ScopedLock lock(m_Mutex);
            constexpr size_t maxPending = 4u;
            if (bWaitForSpace)
            {
                m_SpaceAvailable.Wait(m_Mutex, [this]()
                {
                    return !m_bRunning || m_Queue.size() < maxPending;
                });
            }
            if (!m_bRunning)
            {
                return false;
            }

            if (m_Queue.size() >= maxPending)
            {
                if (m_bWarnedFull)
                {
                    return false;
                }
                m_bWarnedFull = true;
                bFull = true;
            }
            else
            {
                char filename[48];
                std::snprintf(filename, sizeof(filename), "hitch_frame%llu.json", static_cast<unsigned long long>(frameNumber));
                request.Path = m_Directory + filename;
                if (outPath)
                {
                    *outPath = request.Path;
                }
                m_Queue.push(std::move(request));
                m_bWarnedFull = false;
            }
        }
        if (bFull)
        {
            NORVES_LOG_WARNING("Stats", "ヒッチの書き出し待ちが 4 件あるため、フレーム %llu の記録を破棄しました。",
                               static_cast<unsigned long long>(frameNumber));
            return false;
        }
        m_Wake.NotifyOne();
        return true;
    }

    void HitchDumpWriter::Run()
    {
        for (;;)
        {
            DumpRequest request;
            {
                Thread::ScopedLock lock(m_Mutex);
                m_Wake.Wait(m_Mutex, [this]()
                {
                    return !m_bRunning || !m_Queue.empty();
                });
                if (m_Queue.empty())
                {
                    return;
                }
                request = std::move(m_Queue.front());
                m_Queue.pop();
            }
            m_SpaceAvailable.NotifyOne();

            // 判定後に届いた計測値を待ってから依頼されても、ヒッチより後のフレームは含めない。
            Core::Container::String reason;
            try
            {
                const uint64_t first = request.FrameNumber >= 2u ? request.FrameNumber - 2u : 0u;
                FilterFrameTimelineSnapshot(request.Snapshot, first, request.FrameNumber);
                if (ChromeTraceWriter::WriteToFile(request.Snapshot, request.Path, &reason))
                {
                    NORVES_LOG_INFO("Stats", "ヒッチの記録を書き出しました。%s", request.Path.c_str());
                    continue;
                }
            }
            catch (const std::exception& error)
            {
                reason = error.what();
            }
            NORVES_LOG_WARNING("Stats", "ヒッチの記録を %s に書き出せません。%s", request.Path.c_str(), reason.c_str());
        }
    }
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS
