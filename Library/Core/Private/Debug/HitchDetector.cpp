#include "Debug/HitchDetector.h"

#if NORVES_ENABLE_STATS

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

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
        if (!std::isfinite(frame.FrameMs) || frame.FrameMs <= 0.0f)
        {
            return result;
        }

        result.bEvaluated = true;
        ++m_EvaluatedFrameCount;

        // 起動直後でも、ロード中などの値は中央値に含めない。
        constexpr uint32_t excludeFromWindow = FrameStatsFlags::SuppressLoading | FrameStatsFlags::SuppressHitchDump |
                                               FrameStatsFlags::SuppressExplicit;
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
            result.bHitch = frame.FrameMs > result.ThresholdMs;
            if (result.bHitch)
            {
                ++m_HitchCount;
            }
        }

        if (m_Window.size() < m_Settings.WindowFrames)
        {
            m_Window.reserve(m_Settings.WindowFrames);
            m_Window.push_back(frame.FrameMs);
        }
        else
        {
            m_Window[m_NextIndex] = frame.FrameMs;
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
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS
