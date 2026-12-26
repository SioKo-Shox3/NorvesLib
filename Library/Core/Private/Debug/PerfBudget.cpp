#include "Debug/PerfBudget.h"

#if NORVES_ENABLE_STATS

#include "Asset/AssetFileReader.h"
#include "Debug/FrameStatsHistory.h"
#include "Debug/HitchDetector.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <utility>

namespace NorvesLib::Debug
{
    using Core::Container::String;
    using Core::Container::VariableArray;

    namespace
    {
        constexpr size_t MaxSettingsBytes = 64u * 1024u;
        constexpr double BytesPerMB = 1024.0 * 1024.0;

        void WarnSetting(String* outError, const char* reason)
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

        float ReadBudget(Core::JsonValue value, const char* key, String* outError, const String* passName = nullptr)
        {
            if (!value.IsValid() || value.IsNull())
            {
                return 0.0f;
            }

            const double number = value.AsNumber();
            if (value.IsNumber() && number > 0.0 && number <= FLT_MAX && static_cast<float>(number) > 0.0f)
            {
                return static_cast<float>(number);
            }

            String reason(key);
            if (passName)
            {
                reason += '.';
                reason += *passName;
            }
            reason += " には float で表せる正の有限値を指定してください。";
            WarnSetting(outError, reason.c_str());
            return 0.0f;
        }

        bool IsValidBudget(float budget)
        {
            return budget > 0.0f && std::isfinite(budget);
        }
    }

    bool ParsePerfBudgetSettings(const char* utf8, size_t length, PerfBudgetSettings& outSettings, String* outError)
    {
        if (!utf8 || length == 0u || length > MaxSettingsBytes)
        {
            WarnSetting(outError, "入力が空か、64 KiB を超えています。");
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
        PerfBudgetSettings settings;
        settings.FrameMs = ReadBudget(root.FindMember("frame_ms"), "frame_ms", outError);
        settings.GPUMs = ReadBudget(root.FindMember("gpu_ms"), "gpu_ms", outError);
        settings.GameThreadMs = ReadBudget(root.FindMember("gt_ms"), "gt_ms", outError);
        settings.RenderThreadMs = ReadBudget(root.FindMember("rt_ms"), "rt_ms", outError);
        settings.VideoMemoryMB = ReadBudget(root.FindMember("vram_mb"), "vram_mb", outError);

        const auto passes = root.FindMember("passes");
        if (passes.IsObject())
        {
            for (size_t index = 0u; index < passes.GetObjectSize(); ++index)
            {
                const String& name = passes.GetMemberName(index);
                const float ms = ReadBudget(passes.GetMemberValue(index), "passes", outError, &name);
                if (ms > 0.0f)
                {
                    settings.Passes.push_back({name, ms});
                }
            }
        }
        else if (passes.IsValid() && !passes.IsNull())
        {
            WarnSetting(outError, "passes にはパス名と予算のオブジェクトか null を指定してください。");
        }

        const auto scene = root.FindMember("scene");
        if (scene.IsString())
        {
            settings.Scene = scene.AsString();
        }
        else if (scene.IsValid() && !scene.IsNull())
        {
            WarnSetting(outError, "scene には文字列か null を指定してください。");
        }

        outSettings = std::move(settings);
        return true;
    }

    bool LoadPerfBudgetSettings(PerfBudgetSettings& outSettings)
    {
        Core::Asset::AssetReadRequest request;
        request.InputPath = "Config/perf_budget.json";
        request.bAllowAbsolutePath = false;
        request.MaxReadBytes = MaxSettingsBytes;
        const auto asset = Core::Asset::AssetFileReader{}.Read(request);
        if (asset.Status == Core::Asset::AssetReadStatus::FileNotFound)
        {
            outSettings = {};
            static Thread::Atomic<bool> bReportedMissing{false};
            if (!bReportedMissing.Exchange(true))
            {
                NORVES_LOG_INFO("Stats", "Config/perf_budget.json がないため、性能の予算を設定せずに続けます。");
            }
            return false;
        }
        if (!asset.Succeeded())
        {
            NORVES_LOG_WARNING("Stats", "Config/perf_budget.json を読み込めませんでした。読み込み上限は 64 KiB です。");
            return false;
        }
        return ParsePerfBudgetSettings(reinterpret_cast<const char*>(asset.Blob.GetData()), asset.Blob.GetSize(), outSettings);
    }

    void PerfBudgetChecker::Configure(const PerfBudgetSettings& settings)
    {
        m_Settings = settings;
        m_Items.clear();
        m_Passes.clear();
        const auto addItem = [this](PerfBudgetItem item, const char* name, float budget)
        {
            if (IsValidBudget(budget))
            {
                m_Items.push_back({item, name, budget, {}});
            }
        };
        addItem(PerfBudgetItem::Frame, "フレーム", settings.FrameMs);
        addItem(PerfBudgetItem::GPU, "GPU", settings.GPUMs);
        addItem(PerfBudgetItem::GameThread, "GameThread", settings.GameThreadMs);
        addItem(PerfBudgetItem::RenderThread, "RenderThread", settings.RenderThreadMs);
        addItem(PerfBudgetItem::VideoMemory, "ビデオメモリ", settings.VideoMemoryMB);
        for (const auto& pass : settings.Passes)
        {
            if (IsValidBudget(pass.Ms))
            {
                m_Passes.push_back({PerfBudgetItem::Pass, pass.Name, pass.Ms, {}});
            }
        }
        Reset();
    }

    const PerfBudgetSettings& PerfBudgetChecker::GetSettings() const
    {
        return m_Settings;
    }

    void PerfBudgetChecker::Reset()
    {
        for (auto& state : m_Items)
        {
            state.Window = {};
        }
        for (auto& state : m_Passes)
        {
            state.Window = {};
        }
        m_LastCompletedFrame = 0u;
        m_Violations.clear();
        m_TotalViolationCount = 0u;
        m_bVideoMemoryNearLimit = false;
    }

    void PerfBudgetChecker::AddSample(PerfBudgetItem item, uint64_t frameNumber, float value)
    {
        for (auto& state : m_Items)
        {
            if (state.Item == item)
            {
                Evaluate(state, frameNumber, &value);
                return;
            }
        }
    }

    void PerfBudgetChecker::AddPassSample(const String& passName, uint64_t frameNumber, float gpuMs)
    {
        for (auto& state : m_Passes)
        {
            if (state.Name == passName)
            {
                Evaluate(state, frameNumber, &gpuMs);
                return;
            }
        }
    }

    void PerfBudgetChecker::AdvanceToFrame(uint64_t frameNumber)
    {
        m_LastCompletedFrame = frameNumber;
        const auto advance = [this, frameNumber](ItemState& state)
        {
            if (state.Window.bViolating && state.Window.LatestSampleFrame < frameNumber)
            {
                Evaluate(state, frameNumber, nullptr);
            }
        };
        for (auto& state : m_Items)
        {
            advance(state);
        }
        for (auto& state : m_Passes)
        {
            advance(state);
        }
    }

    void PerfBudgetChecker::Evaluate(ItemState& state, uint64_t frameNumber, const float* value)
    {
        auto& window = state.Window;
        auto& current = window.Samples[frameNumber % WindowFrames];
        if (value)
        {
            // 遅れて届いた標本も自身のフレームで判定する。窓を過ぎた分で新しい標本を上書きしない。
            if (!std::isfinite(*value) || *value < 0.0f ||
                (frameNumber < m_LastCompletedFrame && m_LastCompletedFrame - frameNumber >= WindowFrames) ||
                (current.bValid && current.FrameNumber > frameNumber))
            {
                return;
            }
            current = {frameNumber, *value, true};
            window.LatestSampleFrame = std::max(window.LatestSampleFrame, frameNumber);
        }

        float samples[WindowFrames];
        uint32_t sampleCount = 0u;
        uint32_t p95ExceedCount = 0u;
        uint32_t entryExceedCount = 0u;
        bool bHasValueWithinBudget = false;
        for (const auto& sample : window.Samples)
        {
            if (!sample.bValid || sample.FrameNumber > frameNumber || frameNumber - sample.FrameNumber >= WindowFrames)
            {
                continue;
            }
            samples[sampleCount++] = sample.Value;
            p95ExceedCount += sample.bP95Exceeded;
            entryExceedCount += sample.bP95ExceededForEntry;
            bHasValueWithinBudget |= sample.Value <= state.Budget;
        }

        const bool bHasEnoughSamplesForEntry = sampleCount >= MinSamplesForEntry;
        float p95 = 0.0f;
        if (value)
        {
            // フレーム統計と同じ切り上げ順位の値だけを選ぶ。
            const uint32_t rank = (sampleCount * 95u + 99u) / 100u;
            std::nth_element(samples, samples + rank - 1u, samples + sampleCount);
            p95 = samples[rank - 1u];
            current.bP95Exceeded = p95 > state.Budget;
            current.bP95ExceededForEntry = bHasEnoughSamplesForEntry && current.bP95Exceeded;
            p95ExceedCount += current.bP95Exceeded;
            entryExceedCount += current.bP95ExceededForEntry;
        }

        // 同じ項目の結果が前後したときも、違反の開始・解除の時点は巻き戻さない。
        if (frameNumber < window.LatestSampleFrame)
        {
            return;
        }
        if (!window.bViolating && value && current.bP95ExceededForEntry &&
            entryExceedCount * RatioDenominator >= sampleCount * EnterNumerator)
        {
            window.bViolating = true;
            ++m_TotalViolationCount;
            window.ViolationIndex = m_Violations.size();
            if (window.ViolationIndex < MaxViolations)
            {
                auto& record = m_Violations.emplace_back();
                record.Item = state.Item;
                if (state.Item == PerfBudgetItem::Pass)
                {
                    record.PassName = state.Name;
                }
                record.Budget = state.Budget;
                record.EntryP95 = p95;
                record.MaxP95 = p95;
                record.FirstFrameNumber = frameNumber;
                record.LastFrameNumber = frameNumber;
                record.bActive = true;
            }
            const char* unit = state.Item == PerfBudgetItem::VideoMemory ? "MB" : "ms";
            NORVES_LOG_WARNING("Stats", "フレーム %llu で %s の予算違反を検出しました。p95 %.3f %s、予算 %.3f %s。",
                               frameNumber, state.Name.c_str(), p95, unit, state.Budget, unit);
        }
        else if (window.bViolating)
        {
            if (value && window.ViolationIndex < MaxViolations)
            {
                auto& record = m_Violations[window.ViolationIndex];
                record.LastFrameNumber = frameNumber;
                if (bHasEnoughSamplesForEntry)
                {
                    record.MaxP95 = std::max(record.MaxP95, p95);
                }
            }
            if (sampleCount == 0u ||
                (bHasValueWithinBudget && p95ExceedCount * RatioDenominator <= sampleCount * ExitNumerator))
            {
                EndViolation(state, frameNumber);
            }
        }
    }

    void PerfBudgetChecker::EndViolation(ItemState& state, uint64_t frameNumber)
    {
        auto& window = state.Window;
        if (window.ViolationIndex < MaxViolations)
        {
            auto& record = m_Violations[window.ViolationIndex];
            record.LastFrameNumber = frameNumber;
            record.bActive = false;
        }
        window.bViolating = false;
        window.ViolationIndex = MaxViolations;
        NORVES_LOG_INFO("Stats", "フレーム %llu で %s の予算違反を解除しました。", frameNumber, state.Name.c_str());
    }

    void PerfBudgetChecker::AddVideoMemorySample(uint64_t frameNumber, uint64_t usageBytes)
    {
        const double usageMB = static_cast<double>(usageBytes) / BytesPerMB;
        AddSample(PerfBudgetItem::VideoMemory, frameNumber, static_cast<float>(usageMB));
    }

    void PerfBudgetChecker::UpdateVideoMemoryWarning(uint64_t frameNumber, uint64_t usageBytes, uint64_t heapBudgetBytes)
    {
        const double usageMB = static_cast<double>(usageBytes) / BytesPerMB;
        double limitMB = static_cast<double>(heapBudgetBytes) / BytesPerMB;
        if (IsValidBudget(m_Settings.VideoMemoryMB) && (heapBudgetBytes == 0u || m_Settings.VideoMemoryMB < limitMB))
        {
            limitMB = m_Settings.VideoMemoryMB;
        }
        if (limitMB == 0.0)
        {
            return;
        }

        if (!m_bVideoMemoryNearLimit && usageMB > limitMB * 0.90)
        {
            m_bVideoMemoryNearLimit = true;
            NORVES_LOG_WARNING("Stats", "フレーム %llu でビデオメモリ使用量が上限の 90%% を超えました。使用量 %.2f MB、上限 %.2f MB。",
                               frameNumber, usageMB, limitMB);
        }
        else if (m_bVideoMemoryNearLimit && usageMB < limitMB * 0.85)
        {
            m_bVideoMemoryNearLimit = false;
        }
    }

    bool PerfBudgetChecker::IsVideoMemoryNearLimit() const
    {
        return m_bVideoMemoryNearLimit;
    }

    bool PerfBudgetChecker::IsViolating(PerfBudgetItem item) const
    {
        const auto& states = item == PerfBudgetItem::Pass ? m_Passes : m_Items;
        for (const auto& state : states)
        {
            if (state.Item == item && state.Window.bViolating)
            {
                return true;
            }
        }
        return false;
    }

    bool PerfBudgetChecker::IsPassViolating(const String& passName) const
    {
        for (const auto& state : m_Passes)
        {
            if (state.Name == passName)
            {
                return state.Window.bViolating;
            }
        }
        return false;
    }

    const VariableArray<PerfBudgetViolation>& PerfBudgetChecker::GetViolations() const
    {
        return m_Violations;
    }

    uint64_t PerfBudgetChecker::GetTotalViolationCount() const
    {
        return m_TotalViolationCount;
    }

    namespace
    {
        using Core::JsonWriter;
        constexpr size_t MaxReportSamples = 100000u;
        constexpr size_t MaxReportHitches = 1000u;

        bool IsValidTime(float ms)
        {
            return std::isfinite(ms) && ms >= 0.0f;
        }

        struct ReportSamples
        {
            VariableArray<float> Values;
            uint64_t Replaced = 0u;

            void Add(float ms)
            {
                if (Values.size() < MaxReportSamples)
                {
                    Values.push_back(ms);
                    return;
                }
                // 上限に達した後は、置き換えた件数から最古の標本の位置が分かる。
                Values[Replaced % MaxReportSamples] = ms;
                ++Replaced;
            }
        };

        void WriteOptionalNumber(JsonWriter& writer, const char* key, float value, bool valid)
        {
            if (valid && std::isfinite(value))
            {
                writer.WriteNumber(key, value);
            }
            else
            {
                writer.WriteNull(key);
            }
        }

        void WriteOptionalString(JsonWriter& writer, const char* key, const String& value)
        {
            if (value.empty())
            {
                writer.WriteNull(key);
            }
            else
            {
                writer.WriteString(key, value);
            }
        }

        void WritePercentiles(JsonWriter& writer, const FrameStatsPercentiles& stats, uint64_t replaced)
        {
            writer.WriteUInt64("samples", stats.SampleCount);
            writer.WriteUInt64("replaced_samples", replaced);
            WriteOptionalNumber(writer, "p50", stats.P50, stats.SampleCount != 0u);
            WriteOptionalNumber(writer, "p95", stats.P95, stats.SampleCount != 0u);
        }

        void WriteTiming(JsonWriter& writer, const char* key, const ReportSamples& samples, VariableArray<float>& scratch)
        {
            scratch = samples.Values;
            const auto stats = FrameStatsHistory::ComputePercentiles(scratch);
            writer.BeginObject(key);
            WritePercentiles(writer, stats, samples.Replaced);
            WriteOptionalNumber(writer, "p99", stats.P99, stats.SampleCount != 0u);
            writer.EndObject();
        }

        using PassSamples = Core::Container::Map<String, ReportSamples>;

        void WritePasses(JsonWriter& writer, const PassSamples& passes, VariableArray<float>& scratch)
        {
            struct PassSummary
            {
                const String* Name;
                FrameStatsPercentiles Stats;
                uint64_t Replaced;
                float MaxMs;
            };
            VariableArray<PassSummary> summaries;
            summaries.reserve(passes.size());
            for (const auto& [name, samples] : passes)
            {
                scratch = samples.Values;
                const auto stats = FrameStatsHistory::ComputePercentiles(scratch);
                if (!scratch.empty())
                {
                    summaries.push_back({&name, stats, samples.Replaced, scratch.back()});
                }
            }
            std::sort(summaries.begin(), summaries.end(), [](const PassSummary& a, const PassSummary& b)
            {
                return a.Stats.P95 == b.Stats.P95 ? *a.Name < *b.Name : a.Stats.P95 > b.Stats.P95;
            });

            writer.BeginArray("gpu_passes");
            for (const auto& pass : summaries)
            {
                writer.BeginObject();
                writer.WriteString("name", *pass.Name);
                WritePercentiles(writer, pass.Stats, pass.Replaced);
                writer.WriteNumber("max", pass.MaxMs);
                writer.EndObject();
            }
            writer.EndArray();
        }

        void WriteHitch(JsonWriter& writer, const HitchReport& report)
        {
            writer.BeginObject();
            writer.WriteUInt64("frame", report.FrameNumber);
            writer.WriteNumber("frame_ms", report.FrameMs);
            writer.WriteNumber("threshold_ms", report.ThresholdMs);
            writer.WriteNumber("median_ms", report.BaselineMedianMs);
            WriteOptionalNumber(writer, "gt_ms", report.GameThreadMs, report.bGameThreadMsValid);
            WriteOptionalNumber(writer, "rt_ms", report.RenderThreadMs, report.bRenderThreadMsValid);
            WriteOptionalNumber(writer, "gpu_ms", report.GPUMs, report.bGPUMsValid);
            WriteOptionalString(writer, "top_gpu_pass", report.TopGPUPassName);
            WriteOptionalNumber(writer, "top_gpu_pass_ms", report.TopGPUPassMs, !report.TopGPUPassName.empty());
            writer.BeginArray("top_scopes");
            for (const auto& scope : report.TopScopes)
            {
                writer.BeginObject();
                writer.WriteString("name", scope.Name);
                writer.WriteNumber("self_ms", scope.SelfMs);
                writer.EndObject();
            }
            writer.EndArray();
            writer.WriteBool("streaming", (report.Flags & FrameStatsFlags::LabelStreaming) != 0u);
            writer.WriteBool("skeletal_pending", (report.Flags & FrameStatsFlags::LabelSkeletalPending) != 0u);
            WriteOptionalString(writer, "dump_path", report.DumpPath);
            writer.EndObject();
        }

        void WriteBudget(JsonWriter& writer, const PerfBudgetSettings& settings)
        {
            writer.BeginObject("budget");
            WriteOptionalNumber(writer, "frame_ms", settings.FrameMs, IsValidBudget(settings.FrameMs));
            WriteOptionalNumber(writer, "gpu_ms", settings.GPUMs, IsValidBudget(settings.GPUMs));
            WriteOptionalNumber(writer, "gt_ms", settings.GameThreadMs, IsValidBudget(settings.GameThreadMs));
            WriteOptionalNumber(writer, "rt_ms", settings.RenderThreadMs, IsValidBudget(settings.RenderThreadMs));
            WriteOptionalNumber(writer, "vram_mb", settings.VideoMemoryMB, IsValidBudget(settings.VideoMemoryMB));
            if (settings.Passes.empty())
            {
                writer.WriteNull("passes");
            }
            else
            {
                writer.BeginObject("passes");
                for (const auto& pass : settings.Passes)
                {
                    WriteOptionalNumber(writer, pass.Name.c_str(), pass.Ms, IsValidBudget(pass.Ms));
                }
                writer.EndObject();
            }
            WriteOptionalString(writer, "scene", settings.Scene);
            writer.EndObject();
        }

        const char* BudgetItemName(PerfBudgetItem item)
        {
            switch (item)
            {
            case PerfBudgetItem::Frame: return "frame";
            case PerfBudgetItem::GPU: return "gpu";
            case PerfBudgetItem::GameThread: return "gt";
            case PerfBudgetItem::RenderThread: return "rt";
            case PerfBudgetItem::VideoMemory: return "vram";
            case PerfBudgetItem::Pass: return "pass";
            }
            return "unknown";
        }

        void WriteViolations(JsonWriter& writer, const PerfBudgetChecker& checker)
        {
            const auto& violations = checker.GetViolations();
            const uint64_t count = checker.GetTotalViolationCount();
            writer.BeginObject("budget_violations");
            writer.WriteUInt64("count", count);
            writer.WriteUInt64("omitted", count - violations.size());
            writer.BeginArray("list");
            for (const auto& violation : violations)
            {
                writer.BeginObject();
                writer.WriteString("item", BudgetItemName(violation.Item));
                if (violation.Item == PerfBudgetItem::Pass)
                {
                    writer.WriteString("pass", violation.PassName);
                }
                else
                {
                    writer.WriteNull("pass");
                }
                writer.WriteNumber("budget", violation.Budget);
                writer.WriteNumber("entry_p95", violation.EntryP95);
                writer.WriteNumber("max_p95", violation.MaxP95);
                writer.WriteUInt64("first_frame", violation.FirstFrameNumber);
                writer.WriteUInt64("last_frame", violation.LastFrameNumber);
                writer.WriteBool("active", violation.bActive);
                writer.EndObject();
            }
            writer.EndArray();
            writer.EndObject();
        }

        void WriteVideoMemory(JsonWriter& writer, const VideoMemoryBreakdown& memory, bool nearLimit)
        {
            const auto writeBytes = [&writer](const char* key, uint64_t bytes, bool valid)
            {
                if (valid)
                {
                    writer.WriteUInt64(key, bytes);
                }
                else
                {
                    writer.WriteNull(key);
                }
            };

            writer.BeginObject("vram");
            writer.WriteBool("heap_valid", memory.bHeapValid);
            writeBytes("heap_usage_bytes", memory.HeapUsageBytes, memory.bHeapValid);
            writeBytes("heap_budget_bytes", memory.HeapBudgetBytes, memory.bHeapValid);
            writer.WriteBool("limited", memory.bLimited);
            writer.WriteUInt64("ceiling_bytes", memory.CeilingBytes);
            writer.WriteUInt64("virtual_texture_target_bytes", memory.VirtualTextureTargetBytes);
            writer.WriteUInt64("geometry_target_bytes", memory.GeometryTargetBytes);
            writer.WriteUInt64("shadow_map_target_bytes", memory.ShadowMapTargetBytes);
            writer.WriteUInt64("fixed_pool_bytes", memory.FixedPoolBytes);
            writer.WriteUInt64("non_pool_bytes", memory.NonPoolBytes);
            writer.WriteBool("non_pool_estimated", memory.bNonPoolEstimated);
            writer.WriteBool("transient_pool_valid", memory.bTransientPoolValid);
            writeBytes("transient_pool_bytes", memory.TransientPoolBytes, memory.bTransientPoolValid);
            writer.WriteBool("unaccounted_valid", memory.bUnaccountedValid);
            writeBytes("unaccounted_bytes", memory.UnaccountedBytes, memory.bUnaccountedValid);
            writer.WriteBool("near_limit", nearLimit);
            writer.EndObject();
        }

        bool SaveReport(const String& path, const JsonWriter& writer)
        {
            if (!writer.IsComplete())
            {
                NORVES_LOG_WARNING("Stats", "性能報告を %s に保存できません。JSON の作成に失敗しました。", path.c_str());
                return false;
            }
            const String parent = Core::Platform::GetParentPath(path);
            if (!parent.empty())
            {
                const auto result = Core::Platform::CreateDirectories(parent);
                if (!result.bSuccess)
                {
                    NORVES_LOG_WARNING("Stats", "性能報告の保存先 %s の親フォルダを作成できません。%s（エラー %u）",
                                       path.c_str(), result.Message.c_str(), result.NativeError);
                    return false;
                }
            }

            const String text = writer.ToString();
            const Core::Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
            const auto result = Core::Platform::WriteFileAtomic(path, bytes, false);
            if (!result.bSuccess)
            {
                NORVES_LOG_WARNING("Stats", "性能報告を %s に保存できません。%s（エラー %u）",
                                   path.c_str(), result.Message.c_str(), result.NativeError);
                return false;
            }
            NORVES_LOG_INFO("Stats", "性能報告を %s に保存しました。", path.c_str());
            return true;
        }
    }

    struct PerfReportRecorder::Recording
    {
        String OutputPath;
        ReportSamples Frame;
        ReportSamples GameThread;
        ReportSamples RenderThread;
        ReportSamples GPU;
        PassSamples Passes;
        VariableArray<HitchReport> Hitches;
        uint64_t OmittedHitches = 0u;
    };

    PerfReportRecorder::PerfReportRecorder() = default;
    PerfReportRecorder::~PerfReportRecorder() = default;

    void PerfReportRecorder::Start(const String& outputPath)
    {
        Reset();
        if (!outputPath.empty())
        {
            m_Recording = Core::Container::MakeUnique<Recording>();
            m_Recording->OutputPath = outputPath;
        }
    }

    bool PerfReportRecorder::IsActive() const
    {
        return m_Recording != nullptr;
    }

    void PerfReportRecorder::Reset()
    {
        m_Recording.reset();
    }

    void PerfReportRecorder::AddFrameMs(float ms)
    {
        if (IsActive() && IsValidTime(ms))
        {
            m_Recording->Frame.Add(ms);
        }
    }

    void PerfReportRecorder::AddGameThreadMs(float ms)
    {
        if (IsActive() && IsValidTime(ms))
        {
            m_Recording->GameThread.Add(ms);
        }
    }

    void PerfReportRecorder::AddRenderThreadMs(float ms)
    {
        if (IsActive() && IsValidTime(ms))
        {
            m_Recording->RenderThread.Add(ms);
        }
    }

    void PerfReportRecorder::AddGPUMs(float ms)
    {
        if (IsActive() && IsValidTime(ms))
        {
            m_Recording->GPU.Add(ms);
        }
    }

    void PerfReportRecorder::AddPassMs(const String& passName, float ms)
    {
        if (IsActive() && IsValidTime(ms))
        {
            m_Recording->Passes[passName].Add(ms);
        }
    }

    void PerfReportRecorder::AddHitch(const HitchReport& report)
    {
        if (!IsActive())
        {
            return;
        }
        if (m_Recording->Hitches.size() >= MaxReportHitches)
        {
            ++m_Recording->OmittedHitches;
            return;
        }
        m_Recording->Hitches.push_back(report);
    }

    bool PerfReportRecorder::Write(const PerfReportInfo& info, const PerfBudgetChecker& checker,
                                   const VideoMemoryBreakdown& memory)
    {
        if (!IsActive())
        {
            return false;
        }

        const auto& recording = *m_Recording;
        Core::JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteUInt64("version", 1u);
        writer.WriteString("configuration", info.Configuration);
        writer.BeginObject("resolution");
        writer.WriteUInt64("width", info.Width);
        writer.WriteUInt64("height", info.Height);
        writer.EndObject();
        writer.WriteBool("vsync", info.bVSync);
        WriteOptionalString(writer, "scene", info.Scene);
        writer.BeginObject("frames");
        writer.WriteUInt64("ticks", info.TickCount);
        writer.WriteUInt64("rendered", info.RenderedFrameCount);
        writer.WriteUInt64("dropped_gpu_timing_frames", info.DroppedGPUTimingFrameCount);
        writer.WriteUInt64("dropped_render_thread_timings", info.DroppedRenderFrameTimingCount);
        writer.EndObject();

        // 保存後も古い順に置き換えられるよう、分位の計算では標本の写しだけを並べ替える。
        VariableArray<float> scratch;
        WriteTiming(writer, "frame_ms", recording.Frame, scratch);
        WriteTiming(writer, "gt_ms", recording.GameThread, scratch);
        WriteTiming(writer, "rt_ms", recording.RenderThread, scratch);
        WriteTiming(writer, "gpu_ms", recording.GPU, scratch);
        WritePasses(writer, recording.Passes, scratch);

        writer.BeginObject("hitches");
        writer.WriteUInt64("count", info.HitchCount);
        writer.WriteUInt64("omitted", recording.OmittedHitches);
        writer.BeginArray("list");
        for (const auto& hitch : recording.Hitches)
        {
            WriteHitch(writer, hitch);
        }
        writer.EndArray();
        writer.EndObject();

        WriteBudget(writer, checker.GetSettings());
        WriteViolations(writer, checker);
        WriteVideoMemory(writer, memory, checker.IsVideoMemoryNearLimit());
        writer.EndObject();
        return SaveReport(recording.OutputPath, writer);
    }
}

#endif
