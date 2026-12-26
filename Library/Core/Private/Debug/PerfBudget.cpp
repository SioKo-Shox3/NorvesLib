#include "Debug/PerfBudget.h"

#if NORVES_ENABLE_STATS

#include "Asset/AssetFileReader.h"
#include "Debug/FrameStatsHistory.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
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
    } // namespace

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
        m_Scratch.clear();
        m_Violations.clear();
        m_TotalViolationCount = 0u;
        m_bVideoMemoryNearLimit = false;
    }

    void PerfBudgetChecker::AddSample(PerfBudgetItem item, uint64_t frameNumber, float value, float limitScale)
    {
        if (!std::isfinite(limitScale) || limitScale < 0.0f)
        {
            return;
        }
        for (auto& state : m_Items)
        {
            if (state.Item == item)
            {
                Evaluate(state, frameNumber, value, limitScale);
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
                Evaluate(state, frameNumber, gpuMs, 1.0f);
                return;
            }
        }
    }

    void PerfBudgetChecker::EndPassSamples(uint64_t frameNumber)
    {
        for (auto& state : m_Passes)
        {
            auto& window = state.Window;
            if (window.bReceived)
            {
                window.bReceived = false;
                window.MissingFrames = 0u;
            }
            else if (window.SampleCount > 0u && ++window.MissingFrames >= MissingPassFrames)
            {
                if (window.bViolating)
                {
                    EndViolation(state, frameNumber);
                }
                window = {};
            }
        }
    }

    void PerfBudgetChecker::Evaluate(ItemState& state, uint64_t frameNumber, float value, float limitScale)
    {
        if (!std::isfinite(value) || value < 0.0f)
        {
            return;
        }

        auto& window = state.Window;
        window.bReceived = true;
        window.Samples[window.NextSample] = value;
        window.NextSample = (window.NextSample + 1u) % SampleWindowSize;
        window.SampleCount = std::min(window.SampleCount + 1u, SampleWindowSize);
        if (window.SampleCount < SampleWindowSize)
        {
            return;
        }

        m_Scratch.assign(window.Samples, window.Samples + SampleWindowSize);
        const float p95 = FrameStatsHistory::ComputePercentiles(m_Scratch).P95;
        // 未判定の位置は超過なし。判定が 60 回に満たなくても 45 回超過した時点で違反に入る。
        bool& bExceeded = window.Exceeded[window.NextDecision];
        window.ExceedCount -= bExceeded;
        bExceeded = p95 > state.Budget * limitScale;
        window.ExceedCount += bExceeded;
        window.NextDecision = (window.NextDecision + 1u) % DecisionWindowSize;

        if (!window.bViolating && window.ExceedCount >= EnterCount)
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
            NORVES_LOG_WARNING("Stats", "フレーム %llu で %s の予算違反を検出しました。p95 %.3f %s、予算 %.3f %s、倍率 %.3f。",
                               frameNumber, state.Name.c_str(), p95, unit, state.Budget, unit, limitScale);
        }
        else if (window.bViolating)
        {
            if (window.ViolationIndex < MaxViolations)
            {
                auto& record = m_Violations[window.ViolationIndex];
                record.LastFrameNumber = frameNumber;
                record.MaxP95 = std::max(record.MaxP95, p95);
            }
            if (window.ExceedCount <= ExitCount)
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

    void PerfBudgetChecker::UpdateVideoMemory(uint64_t frameNumber, uint64_t usageBytes, uint64_t heapBudgetBytes)
    {
        const double usageMB = static_cast<double>(usageBytes) / BytesPerMB;
        double limitMB = static_cast<double>(heapBudgetBytes) / BytesPerMB;
        if (IsValidBudget(m_Settings.VideoMemoryMB))
        {
            if (heapBudgetBytes == 0u || m_Settings.VideoMemoryMB < limitMB)
            {
                limitMB = m_Settings.VideoMemoryMB;
            }
            AddSample(PerfBudgetItem::VideoMemory, frameNumber, static_cast<float>(usageMB));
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
} // namespace NorvesLib::Debug

#endif
