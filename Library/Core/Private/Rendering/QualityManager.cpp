#include "Rendering/QualityManager.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetReadRequest.h"
#include "Container/UnorderedMap.h"
#include "Engine/DisplaySettings.h"
#include "Logging/LogMacros.h"
#include "Rendering/BloomPass.h"
#include "Rendering/DepthOfFieldPass.h"
#include "Rendering/GridSimulationTypes.h"
#include "Rendering/PointShadowSnapshot.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <type_traits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    QualityTierTable MakeDefaultQualityTierTable()
    {
        QualityTierTable table{};
        for (uint32_t index = 0; index < QualityTierCount; ++index)
        {
            table.Tiers[index].Name = GetQualityTierName(static_cast<QualityTier>(index));
        }

        // High は QualityTierSettings{} のままにし、ほかのティアは異なる項目だけを設定する。
        auto& medium = table.Tiers[static_cast<uint32_t>(QualityTier::Medium)].Settings;
        medium.RenderScaleRange.Min = 0.75f;
        medium.Shadow = {1024u, 200.0f, 256u, 2u};
        medium.GI = {false, true, 0.5f};
        medium.AO.Samples = 3u;
        medium.SSR.MaxSteps = 32u;
        medium.Bloom.MipCount = 5u;
        medium.DOF.WideSampleCount = 24u;
        medium.Volumetrics.Steps = 24u;
        medium.Volumetrics.FogOnlySteps = 18u;
        medium.Gas = {2u, 0.75f, 1u}; // 仮の値
        medium.LodBias = 1.5f;

        auto& low = table.Tiers[static_cast<uint32_t>(QualityTier::Low)].Settings;
        low.RenderScaleRange.Min = 0.5f;
        low.Shadow = {1024u, 60.0f, 256u, 1u};
        low.GI = {false, false, 0.5f};
        low.AO.Samples = 2u;
        low.SSR = {false, 16u};
        low.Bloom.MipCount = 4u;
        low.DOF = {false, 24u};
        low.MotionBlur.bEnabled = false;
        low.TAA.bEnabled = false;
        low.Volumetrics.Steps = 16u;
        low.Volumetrics.FogOnlySteps = 12u;
        low.Gas = {1u, 0.5f, 1u}; // 仮の値
        low.LodBias = 2.0f;
        return table;
    }

    namespace
    {
        using Container::String;

        template<typename T>
        String ValueText(T value)
        {
            if constexpr (std::is_same_v<T, bool>)
            {
                return value ? "true" : "false";
            }
            else
            {
                if constexpr (std::is_floating_point_v<T>)
                {
                    if (value == INFINITY)
                    {
                        return "0（上限なし）";
                    }
                }
                char buffer[64];
                const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
                String text;
                text.append(buffer, result.ptr - buffer);
                return text;
            }
        }

        // 読み取る項目名をそのまま既知のキーの一覧に使い、各節で未対応のキーを見つける。
        class SectionReader
        {
        public:
            SectionReader(JsonValue object, const String& path, QualityTierTableReport* report)
                : m_Object(object), m_Path(path), m_Report(report)
            {
            }

            JsonValue Get(const char* key)
            {
                if (m_Report)
                {
                    m_Keys.push_back(key);
                }
                return m_Object.FindMember(key);
            }

            void Warn(const String& key, const String& message) const
            {
                if (m_Report)
                {
                    m_Report->Warnings.push_back(Path(key) + ": " + message);
                }
            }

            void WarnUnknownKeys() const
            {
                if (!m_Report)
                {
                    return;
                }
                for (size_t i = 0; i < m_Object.GetObjectSize(); ++i)
                {
                    const auto& key = m_Object.GetMemberName(i);
                    if (std::find(m_Keys.begin(), m_Keys.end(), key) == m_Keys.end())
                    {
                        Warn(key, "未対応のキーを無視しました");
                    }
                }
            }

            void Section(const char* key, auto read)
            {
                const auto value = Get(key);
                if (value.IsObject())
                {
                    SectionReader child(value, Path(key), m_Report);
                    read(child);
                    child.WarnUnknownKeys();
                }
                else if (value.IsValid())
                {
                    Warn(key, "オブジェクトを指定してください。既定値を使います");
                }
            }

            void Boolean(const char* key, bool& out)
            {
                const auto value = Get(key);
                if (value.IsBoolean())
                {
                    out = value.AsBool();
                }
                else if (value.IsValid())
                {
                    Warn(key, "真偽値を指定してください。既定値を使います");
                }
            }

            template<typename T>
            void Number(const char* key, T& out, double minimum, double maximum, bool nullable = false)
            {
                const auto value = Get(key);
                if (!value.IsValid())
                {
                    return;
                }
                if (nullable && value.IsNull())
                {
                    out = 0;
                    return;
                }
                if constexpr (std::is_integral_v<T>)
                {
                    if (!value.IsIntegerLiteral())
                    {
                        Warn(key, "整数を指定してください。既定値を使います");
                        return;
                    }
                }
                else if (!value.IsNumber())
                {
                    Warn(key, "数値を指定してください。既定値を使います");
                    return;
                }

                // 負の整数や大きな数も、格納先の型に変換する前に範囲内に収める。
                const double input = value.AsNumber();
                const double clamped = std::clamp(input, minimum, maximum);
                if (input != clamped)
                {
                    Warn(key, "範囲外の値 " + ValueText(input) + " を " + ValueText(clamped) + " にしました");
                }
                out = static_cast<T>(clamped);
            }

            void ExtraKnobs(QualityTierSettings& settings)
            {
                const auto knobs = Get("extra_knobs");
                if (!knobs.IsObject())
                {
                    if (knobs.IsValid())
                    {
                        Warn("extra_knobs", "オブジェクトを指定してください。この項目を無視しました");
                    }
                    return;
                }

                for (size_t i = 0; i < knobs.GetObjectSize(); ++i)
                {
                    const auto& key = knobs.GetMemberName(i);
                    const auto value = knobs.GetMemberValue(i);
                    if (!value.IsNumber())
                    {
                        Warn("extra_knobs." + key, "数値以外の値を無視しました");
                        continue;
                    }
                    const double input = value.AsNumber();
                    const double clamped = std::clamp<double>(input, -FLT_MAX, FLT_MAX);
                    if (input != clamped)
                    {
                        Warn("extra_knobs." + key, "値を float で表せる範囲に収めました");
                    }
                    settings.ExtraKnobs.push_back({Identity(key), static_cast<float>(clamped)});
                }
            }

        private:
            String Path(const String& key) const
            {
                return m_Path.empty() ? key : m_Path + "." + key;
            }

            JsonValue m_Object;
            String m_Path;
            QualityTierTableReport* m_Report;
            Container::VariableArray<const char*> m_Keys;
        };

        void ReadDynamicResolutionSteps(SectionReader& fields, Container::VariableArray<float>& out)
        {
            const auto values = fields.Get("steps");
            if (!values.IsArray())
            {
                if (values.IsValid())
                {
                    fields.Warn("steps", "倍率を数値の配列で指定してください。既定値を使います");
                }
                return;
            }

            Container::VariableArray<float> steps;
            for (size_t i = 0; i < values.GetArraySize(); ++i)
            {
                const auto value = values.GetArrayElement(i);
                if (!value.IsNumber() || !std::isfinite(value.AsNumber()))
                {
                    fields.Warn("steps[" + ValueText(i) + "]", "有限の数値でない値を無視しました");
                    continue;
                }

                const double input = value.AsNumber();
                const double clamped = std::clamp(input, 0.5, 1.0);
                if (input != clamped)
                {
                    fields.Warn("steps[" + ValueText(i) + "]",
                                "範囲外の値 " + ValueText(input) + " を " + ValueText(clamped) + " にしました");
                }
                steps.push_back(static_cast<float>(clamped));
            }

            if (steps.empty())
            {
                fields.Warn("steps", "有効な倍率がないため、既定値を使います");
                return;
            }
            std::sort(steps.rbegin(), steps.rend());
            steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
            if (steps.size() > MaxDynamicResolutionStepCount)
            {
                steps.resize(MaxDynamicResolutionStepCount);
                fields.Warn("steps", "段数が上限を超えたため、倍率の大きい順に " +
                            ValueText(MaxDynamicResolutionStepCount) + " 段を残しました");
            }
            out = std::move(steps);
        }

        void ReadTier(SectionReader& tier, QualityTierEntry& entry)
        {
            auto& settings = entry.Settings;
            tier.Section("targets", [&](SectionReader& fields)
            {
                auto& targets = entry.Targets;
                fields.Number("fps", targets.Fps, 0, 1000, true);
                fields.Number("width", targets.Width, 0, 16384, true);
                fields.Number("height", targets.Height, 0, 16384, true);
                const auto spec = fields.Get("minimum_spec");
                if (spec.IsString())
                {
                    targets.MinimumSpec = spec.AsString();
                }
                else if (spec.IsValid() && !spec.IsNull())
                {
                    fields.Warn("minimum_spec", "文字列か null を指定してください。既定値を使います");
                }
            });
            tier.Section("render_scale_range", [&](SectionReader& fields)
            {
                auto& range = settings.RenderScaleRange;
                fields.Number("min", range.Min, 0.25, 1);
                fields.Number("max", range.Max, 0.25, 1);
                if (range.Min > range.Max)
                {
                    fields.Warn("min", "最小値が最大値を超えたため、最大値 " + ValueText(range.Max) + " に合わせました");
                    range.Min = range.Max;
                }
            });
            tier.Section("dynamic_resolution", [&](SectionReader& fields)
            {
                fields.Number("target_gpu_ms", settings.DynamicResolution.TargetGpuMs, 0, 1000, true);
                ReadDynamicResolutionSteps(fields, settings.DynamicResolution.Steps);
            });
            tier.Section("shadow", [&](SectionReader& fields)
            {
                auto& shadow = settings.Shadow;
                fields.Number("resolution", shadow.Resolution, 256, 8192);
                fields.Number("max_distance", shadow.MaxDistance, 0, 100000);
                fields.Number("point_resolution", shadow.PointResolution, 64, 4096);
                fields.Number("max_point_lights", shadow.MaxPointLights, 0, PointShadowMaxLights);
            });
            tier.Section("gi", [&](SectionReader& fields)
            {
                fields.Boolean("rtgi", settings.GI.bRTGI);
                fields.Boolean("ddgi", settings.GI.bDDGI);
                fields.Number("ddgi_probe_scale", settings.GI.DDGIProbeScale, 0.125, 1);
            });
            tier.Section("ao", [&](SectionReader& fields)
            {
                fields.Boolean("enabled", settings.AO.bEnabled);
                fields.Number("slices", settings.AO.Slices, 1, 8);
                fields.Number("samples", settings.AO.Samples, 1, 16);
            });
            tier.Section("ssr", [&](SectionReader& fields)
            {
                fields.Boolean("enabled", settings.SSR.bEnabled);
                fields.Number("max_steps", settings.SSR.MaxSteps, 1, 256);
            });
            tier.Section("bloom", [&](SectionReader& fields)
            {
                fields.Number("mip_count", settings.Bloom.MipCount, 1, BloomPass::MaxBloomMipCount);
            });
            tier.Section("dof", [&](SectionReader& fields)
            {
                fields.Boolean("enabled", settings.DOF.bEnabled);
                auto& count = settings.DOF.WideSampleCount;
                fields.Number("wide_sample_count", count, 24, 96);
                const auto snapped = SnapDepthOfFieldWideSampleCount(count);
                if (count != snapped)
                {
                    fields.Warn("wide_sample_count", "標本数 " + ValueText(count) + " を " + ValueText(snapped) + " に丸めました");
                    count = snapped;
                }
            });
            tier.Section("motion_blur", [&](SectionReader& fields) { fields.Boolean("enabled", settings.MotionBlur.bEnabled); });
            tier.Section("taa", [&](SectionReader& fields) { fields.Boolean("enabled", settings.TAA.bEnabled); });
            tier.Section("volumetrics", [&](SectionReader& fields)
            {
                fields.Number("steps", settings.Volumetrics.Steps, 8, 64);
                fields.Number("fog_only_steps", settings.Volumetrics.FogOnlySteps, 8, 64);
            });
            tier.Section("gas", [&](SectionReader& fields)
            {
                fields.Number("max_active_domains", settings.Gas.MaxActiveDomains, 0, GridSimulationMaxDomains);
                fields.Number("max_active_volumes", settings.Gas.MaxActiveVolumes, 0, GridSimulationMaxDomains);
                fields.Number("pressure_iteration_scale", settings.Gas.PressureIterationScale, 0.1, 1);
            });
            tier.Number("lod_bias", settings.LodBias, 0.25, 8);
            tier.ExtraKnobs(settings);
        }
    }

    bool ParseQualityTierTable(const Container::String& json, QualityTierTable& outTable, QualityTierTableReport* report)
    {
        outTable = MakeDefaultQualityTierTable();
        if (report)
        {
            *report = {};
        }
        JsonDocument document;
        if (!JsonDocument::TryParse(json, document, nullptr))
        {
            if (report)
            {
                report->Error = "描画品質の表を JSON として解析できませんでした";
            }
            return false;
        }
        if (!document.GetRoot().IsObject())
        {
            if (report)
            {
                report->Error = "描画品質の表のルートにはオブジェクトを指定してください";
            }
            return false;
        }

        SectionReader root(document.GetRoot(), "", report);
        const auto tiers = root.Get("tiers");
        const auto schema = root.Get("schema");
        if (schema.IsValid() && (!schema.IsString() || schema.AsString() != "quality_tiers.v1"))
        {
            root.Warn("schema", "未対応の形式です。quality_tiers.v1 として読み込みます");
        }
        root.WarnUnknownKeys();
        if (!tiers.IsObject())
        {
            if (report)
            {
                report->Error = "描画品質の表には tiers オブジェクトが必要です";
            }
            return false;
        }

        SectionReader rows(tiers, "tiers", report);
        for (auto& entry : outTable.Tiers)
        {
            rows.Section(entry.Name.c_str(), [&](SectionReader& tier) { ReadTier(tier, entry); });
        }
        rows.WarnUnknownKeys();
        CheckQualityTierMonotonic(outTable, report);
        return true;
    }

    bool CheckQualityTierMonotonic(const QualityTierTable& table, QualityTierTableReport* report)
    {
        bool ordered = true;
        for (uint32_t i = 1; i < QualityTierCount; ++i)
        {
            const auto& upper = table.Tiers[i - 1].Settings;
            const auto& lower = table.Tiers[i].Settings;
            const auto check = [&](const String& path, auto high, auto low, bool bSmallerIsBetter = false)
            {
                if (bSmallerIsBetter ? high > low : high < low)
                {
                    ordered = false;
                    if (report)
                    {
                        report->Warnings.push_back("品質のティアの並びが崩れています: " + path + " " +
                            GetQualityTierName(static_cast<QualityTier>(i - 1)) + "=" + ValueText(high) +
                            (bSmallerIsBetter ? " > " : " < ") + GetQualityTierName(static_cast<QualityTier>(i)) + "=" +
                            ValueText(low) + (bSmallerIsBetter ? "(小さいほど高品質)" : ""));
                    }
                }
            };

            check("render_scale_range.min", upper.RenderScaleRange.Min, lower.RenderScaleRange.Min);
            check("render_scale_range.max", upper.RenderScaleRange.Max, lower.RenderScaleRange.Max);
            check("shadow.resolution", upper.Shadow.Resolution, lower.Shadow.Resolution);
            // 上限なし（0）はどの距離よりも大きい。
            const auto limit = [](float distance) { return distance == 0.0f ? INFINITY : distance; };
            check("shadow.max_distance", limit(upper.Shadow.MaxDistance), limit(lower.Shadow.MaxDistance));
            check("shadow.point_resolution", upper.Shadow.PointResolution, lower.Shadow.PointResolution);
            check("shadow.max_point_lights", upper.Shadow.MaxPointLights, lower.Shadow.MaxPointLights);
            check("gi.rtgi", upper.GI.bRTGI, lower.GI.bRTGI);
            check("gi.ddgi", upper.GI.bDDGI, lower.GI.bDDGI);
            check("gi.ddgi_probe_scale", upper.GI.DDGIProbeScale, lower.GI.DDGIProbeScale);
            check("ao.enabled", upper.AO.bEnabled, lower.AO.bEnabled);
            check("ao.slices", upper.AO.Slices, lower.AO.Slices);
            check("ao.samples", upper.AO.Samples, lower.AO.Samples);
            check("ssr.enabled", upper.SSR.bEnabled, lower.SSR.bEnabled);
            check("ssr.max_steps", upper.SSR.MaxSteps, lower.SSR.MaxSteps);
            check("bloom.mip_count", upper.Bloom.MipCount, lower.Bloom.MipCount);
            check("dof.enabled", upper.DOF.bEnabled, lower.DOF.bEnabled);
            check("dof.wide_sample_count", upper.DOF.WideSampleCount, lower.DOF.WideSampleCount);
            check("motion_blur.enabled", upper.MotionBlur.bEnabled, lower.MotionBlur.bEnabled);
            check("taa.enabled", upper.TAA.bEnabled, lower.TAA.bEnabled);
            check("volumetrics.steps", upper.Volumetrics.Steps, lower.Volumetrics.Steps);
            check("volumetrics.fog_only_steps", upper.Volumetrics.FogOnlySteps, lower.Volumetrics.FogOnlySteps);
            check("gas.max_active_domains", upper.Gas.MaxActiveDomains, lower.Gas.MaxActiveDomains);
            check("gas.max_active_volumes", upper.Gas.MaxActiveVolumes, lower.Gas.MaxActiveVolumes);
            check("gas.pressure_iteration_scale", upper.Gas.PressureIterationScale, lower.Gas.PressureIterationScale);
            check("lod_bias", upper.LodBias, lower.LodBias, true);

            if (upper.ExtraKnobs.empty() || lower.ExtraKnobs.empty())
            {
                continue;
            }
            Container::UnorderedMap<Identity, float, Identity::Hasher> values;
            for (const auto& knob : upper.ExtraKnobs)
            {
                values.emplace(knob.Key, knob.Value);
            }
            for (const auto& knob : lower.ExtraKnobs)
            {
                const auto it = values.find(knob.Key);
                if (it != values.end())
                {
                    check("extra_knobs." + knob.Key.ToString(), it->second, knob.Value);
                }
            }
        }
        return ordered;
    }

    bool LoadQualityTierTable(const Asset::AssetFileReader& reader, QualityTierTable& outTable, QualityTierTableReport* report)
    {
        Asset::AssetReadRequest request;
        request.InputPath = QualityTierTableAssetPath;
        request.bAllowAbsolutePath = false;
        request.MaxReadBytes = 256 * 1024;
        const auto asset = reader.Read(request);
        if (!asset.Succeeded())
        {
            outTable = MakeDefaultQualityTierTable();
            if (report)
            {
                report->Warnings.clear();
                report->Error = request.InputPath + (asset.Status == Asset::AssetReadStatus::SizeTooLarge
                    ? ": ファイルが 256 KiB を超えています" : ": 描画品質の表を読み込めませんでした");
            }
            return false;
        }

        Container::String json;
        if (!asset.Blob.IsEmpty())
        {
            json.append(reinterpret_cast<const char*>(asset.Blob.GetData()), asset.Blob.GetSize());
        }
        return ParseQualityTierTable(json, outTable, report);
    }

    QualityManager::QualityManager()
        : m_Table(MakeDefaultQualityTierTable())
    {
    }

    bool QualityManager::LoadTable(const Asset::AssetFileReader& reader)
    {
        m_bDynamicResolutionConfigured = false;
#if NORVES_ENABLE_LOGGING
        QualityTierTableReport report;
        const bool bLoaded = LoadQualityTierTable(reader, m_Table, &report);
        if (!bLoaded)
        {
            NORVES_LOG_WARNING("QualityManager", "%s。既定の表を使います", report.Error.c_str());
        }
        for (const auto& warning : report.Warnings)
        {
            NORVES_LOG_WARNING("QualityManager", "%s", warning.c_str());
        }
        WarnExtraKnobOrder();
        return bLoaded;
#else
        return LoadQualityTierTable(reader, m_Table, nullptr);
#endif
    }

    const QualityTierTable& QualityManager::GetTable() const
    {
        return m_Table;
    }

    void QualityManager::SetInitialTier(QualityTier tier)
    {
        if (static_cast<uint32_t>(tier) >= QualityTierCount)
        {
            NORVES_LOG_WARNING("QualityManager", "起動時のティア %u は範囲外です。High を使います", static_cast<uint32_t>(tier));
            tier = QualityTier::High;
        }
        m_RequestedTier = tier;
        m_AppliedTier = tier;
        m_bPendingTier.Store(false);
    }

    bool QualityManager::SetTier(QualityTier tier)
    {
        if (static_cast<uint32_t>(tier) >= QualityTierCount)
        {
            NORVES_LOG_WARNING("QualityManager", "ティア %u は範囲外です。現在のティアを維持します", static_cast<uint32_t>(tier));
            return false;
        }

        m_RequestedTier = tier;
        m_bPendingTier.Store(tier != m_AppliedTier);
        return true;
    }

    bool QualityManager::ConsumePendingTier(QualityTier& outTier)
    {
        if (!m_bPendingTier.Exchange(false))
        {
            return false;
        }
        outTier = m_RequestedTier;
        m_AppliedTier = m_RequestedTier;
#if NORVES_ENABLE_LOGGING
        WarnUnregisteredExtraKnobs(GetCurrentSettings());
#endif
        return true;
    }

    bool QualityManager::HasPendingTier() const
    {
        return m_bPendingTier.Load();
    }

    QualityTier QualityManager::GetTier() const
    {
        return m_AppliedTier;
    }

    QualityTier QualityManager::GetRequestedTier() const
    {
        return m_RequestedTier;
    }

    const QualityTierSettings& QualityManager::GetSettings(QualityTier tier) const
    {
        const auto index = static_cast<uint32_t>(tier);
        return m_Table.Tiers[index < QualityTierCount ? index : static_cast<uint32_t>(QualityTier::High)].Settings;
    }

    const QualityTierSettings& QualityManager::GetCurrentSettings() const
    {
        return GetSettings(m_AppliedTier);
    }

    void QualityManager::SetDynamicResolutionTargetOverride(float targetGpuMs)
    {
        m_DynamicResolutionTargetOverride = std::isfinite(targetGpuMs) && targetGpuMs > 0.0f ? targetGpuMs : 0.0f;
    }

    void QualityManager::SetDynamicResolutionAllowed(bool bAllowed)
    {
        m_bDynamicResolutionAllowed = bAllowed;
        if (!bAllowed)
        {
            m_bDynamicResolutionConfigured = false;
            m_DynamicResolutionDecisionGpuMs = 0.0f;
        }
    }

    bool QualityManager::IsDynamicResolutionActive() const
    {
        return m_bDynamicResolutionConfigured && m_DynamicResolution.IsActive();
    }

    float QualityManager::GetDynamicResolutionTargetGpuMs() const
    {
        return m_DynamicResolutionTargetOverride > 0.0f
            ? m_DynamicResolutionTargetOverride : GetCurrentSettings().DynamicResolution.TargetGpuMs;
    }

    float QualityManager::GetDynamicResolutionSmoothedGpuMs() const
    {
        return IsDynamicResolutionActive() ? m_DynamicResolution.GetSmoothedGpuMs() : 0.0f;
    }

    void QualityManager::ConfigureDynamicResolution(float displayScale, float targetGpuMs, uint64_t nextFrameNumber)
    {
        const auto& tier = GetCurrentSettings();
        DynamicResolutionSettings settings;
        settings.TargetGpuMs = targetGpuMs;
        settings.MinScale = tier.RenderScaleRange.Min;
        settings.MaxScale = tier.RenderScaleRange.Max;
        // 表の段は降順。実効倍率がすべて下限に届かなくても、範囲内の最大の段を残す。
        for (float step : tier.DynamicResolution.Steps)
        {
            if (step >= settings.MinScale && step <= settings.MaxScale &&
                (settings.Steps.empty() || displayScale * step >= Engine::MinRenderScale))
            {
                settings.Steps.push_back(step);
            }
        }
        m_DynamicResolution.Configure(settings, nextFrameNumber);
        m_DynamicResolutionTier = GetTier();
        m_DynamicResolutionDisplayScale = displayScale;
        m_DynamicResolutionDecisionGpuMs = 0.0f;
        m_bDynamicResolutionConfigured = true;

#if NORVES_ENABLE_LOGGING
        if (!m_DynamicResolution.IsActive())
        {
            NORVES_LOG_WARNING("QualityManager",
                "ティア %s の render_scale_range と設定倍率 %g では使える段が 1 つのため、動的解像度の倍率を %g に固定します。"
                "内部解像度を変えたい場合は、--quality-tier=medium か --quality-tier=low を指定するか、"
                "表の render_scale_range を広げてください。",
                GetQualityTierName(GetTier()), displayScale, m_DynamicResolution.GetScale());
            return;
        }

        String steps;
        for (float step : m_DynamicResolution.GetSteps())
        {
            if (!steps.empty())
            {
                steps += ", ";
            }
            steps += ValueText(step);
        }
        NORVES_LOG_INFO("QualityManager", "動的解像度を開始します（目標 GPU 時間 %g ms、倍率の段 [%s]、設定倍率 %g）",
                        targetGpuMs, steps.c_str(), displayScale);
#endif
    }

    float QualityManager::UpdateDynamicResolution(float displayScale, uint64_t nextFrameNumber,
                                                  const Container::VariableArray<DynamicResolutionSample>& samples)
    {
        const float targetGpuMs = GetDynamicResolutionTargetGpuMs();
        if (!m_bDynamicResolutionAllowed || targetGpuMs <= 0.0f)
        {
            m_bDynamicResolutionConfigured = false;
            m_DynamicResolutionDecisionGpuMs = 0.0f;
            return 1.0f;
        }
        if (!m_bDynamicResolutionConfigured || m_DynamicResolutionTier != GetTier() ||
            m_DynamicResolutionDisplayScale != displayScale || m_DynamicResolution.GetTargetGpuMs() != targetGpuMs)
        {
            ConfigureDynamicResolution(displayScale, targetGpuMs, nextFrameNumber);
        }
        if (!IsDynamicResolutionActive())
        {
            return m_DynamicResolution.GetScale();
        }
        for (const auto& sample : samples)
        {
            if (m_DynamicResolution.AddSample(sample, nextFrameNumber))
            {
                m_DynamicResolutionDecisionGpuMs = sample.GpuMs;
            }
        }
        return m_DynamicResolution.GetScale();
    }

    void QualityManager::RegisterExtraKnob(Identity key, float defaultValue)
    {
        m_ExtraKnobDefaults.insert_or_assign(key, defaultValue);
#if NORVES_ENABLE_LOGGING
        WarnExtraKnobOrder(key, defaultValue);
#endif
    }

    void QualityManager::UnregisterExtraKnob(Identity key)
    {
        m_ExtraKnobDefaults.erase(key);
    }

    bool QualityManager::IsExtraKnobRegistered(Identity key) const
    {
        return m_ExtraKnobDefaults.contains(key);
    }

    void QualityManager::ReportUnregisteredExtraKnobs() const
    {
#if NORVES_ENABLE_LOGGING
        for (const auto& entry : m_Table.Tiers)
        {
            WarnUnregisteredExtraKnobs(entry.Settings);
        }
#endif
    }

    float QualityManager::GetExtraKnob(Identity key, float fallback) const
    {
        const auto it = m_ExtraKnobDefaults.find(key);
        if (it == m_ExtraKnobDefaults.end())
        {
#if NORVES_ENABLE_LOGGING
            WarnUnregisteredExtraKnob(key);
#endif
            return fallback;
        }

        for (const auto& knob : GetCurrentSettings().ExtraKnobs)
        {
            if (knob.Key == key)
            {
                return knob.Value;
            }
        }
        return it->second;
    }

#if NORVES_ENABLE_LOGGING
    void QualityManager::WarnExtraKnobOrder(Identity key, float defaultValue) const
    {
        float values[QualityTierCount];
        for (uint32_t i = 0; i < QualityTierCount; ++i)
        {
            values[i] = defaultValue;
            for (const auto& knob : m_Table.Tiers[i].Settings.ExtraKnobs)
            {
                if (knob.Key == key)
                {
                    values[i] = knob.Value;
                    break;
                }
            }
        }

        for (uint32_t i = 1; i < QualityTierCount; ++i)
        {
            if (values[i - 1] < values[i])
            {
                NORVES_LOG_WARNING("QualityManager",
                    "品質のティアの並びが崩れています: extra_knobs.%s %s=%s < %s=%s(値のないティアには登録時の既定値 %s を適用)",
                    key.ToString().c_str(),
                    GetQualityTierName(static_cast<QualityTier>(i - 1)), ValueText(values[i - 1]).c_str(),
                    GetQualityTierName(static_cast<QualityTier>(i)), ValueText(values[i]).c_str(),
                    ValueText(defaultValue).c_str());
            }
        }
    }

    void QualityManager::WarnExtraKnobOrder() const
    {
        for (const auto& [key, defaultValue] : m_ExtraKnobDefaults)
        {
            WarnExtraKnobOrder(key, defaultValue);
        }
    }

    void QualityManager::WarnUnregisteredExtraKnobs(const QualityTierSettings& settings) const
    {
        for (const auto& knob : settings.ExtraKnobs)
        {
            if (!IsExtraKnobRegistered(knob.Key))
            {
                WarnUnregisteredExtraKnob(knob.Key);
            }
        }
    }

    void QualityManager::WarnUnregisteredExtraKnob(Identity key) const
    {
        if (m_WarnedExtraKnobs.insert(key).second)
        {
            NORVES_LOG_WARNING("QualityManager", "追加設定「%s」は未登録のため、表の値を使いません", key.ToString().c_str());
        }
    }
#endif
} // namespace NorvesLib::Core::Rendering
