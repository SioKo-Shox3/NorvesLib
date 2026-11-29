// GameThread 専用。Base → Weather → Shot（最上段）の順に重ね、全部空なら bValid=false を返す。
#include "Cinematic/PostProcessLayers.h"

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    using Core::Container::AnsiString;
    using Core::Container::AnsiStringView;

    namespace
    {
        constexpr size_t MaxNameLength = 64;

        bool IsValidName(AnsiStringView name)
        {
            if (!name.data() || name.empty() || name.size() > MaxNameLength)
            {
                return false;
            }
            return std::all_of(name.begin(), name.end(), [](char ch)
            {
                return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            });
        }
    }

    PostProcessLayers::PostProcessLayers()
        : m_AssetRoot(Core::Asset::AssetFileReader::GetCompiledDefaultAssetRoot())
    {
        ResetWeatherMapSource();
    }

    PostProcessLayers::~PostProcessLayers() = default;

    void PostProcessLayers::SetAssetRoot(const AnsiString& assetRoot)
    {
        if (m_AssetRoot == assetRoot)
        {
            return;
        }
        m_AssetRoot = assetRoot;
        ResetWeatherMapSource();
        for (auto& target : m_Targets)
        {
            target.Source = nullptr;
        }
        m_Sources.clear();
    }

    const AnsiString& PostProcessLayers::GetAssetRoot() const
    {
        return m_AssetRoot;
    }

    PostProcessLayers::NamedSource* PostProcessLayers::FindOrLoad(AnsiStringView name, bool* bCreated)
    {
        if (bCreated)
        {
            *bCreated = false;
        }
        if (!IsValidName(name))
        {
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LAYER load_failed=1 name=%s プロファイル名には英数字・ハイフン・アンダースコアを1～64文字で指定してください",
                name.data() && !name.empty() ? AnsiString(name.substr(0, MaxNameLength)).c_str() : "");
            return nullptr;
        }
        for (const auto& entry : m_Sources)
        {
            if (name == AnsiStringView(entry->Name))
            {
                return entry.get();
            }
        }

        auto entry = Core::Container::MakeUnique<NamedSource>();
        entry->Name = name;
        AnsiString path("PostProcess/");
        path += entry->Name;
        path += ".ppprofile.json";
        const bool hasSource = entry->Source.SetSource(m_AssetRoot, path);
        if (!hasSource || !entry->Source.Poll(0.0))
        {
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LAYER load_failed=1 name=%s プロファイルを読み込めませんでした。%s",
                entry->Name.c_str(), entry->Source.GetLastError().c_str());
            if (!hasSource)
            {
                return nullptr;
            }
        }
        if (bCreated)
        {
            *bCreated = true;
        }
        return m_Sources.emplace_back(std::move(entry)).get();
    }

    PostProcessLayers::LayerTarget& PostProcessLayers::Target(Layer layer)
    {
        return m_Targets[static_cast<unsigned>(layer)];
    }

    void PostProcessLayers::ApplyTarget(Layer layer)
    {
        const auto& target = Target(layer);
        if (!target.bAssigned)
        {
            return;
        }
        Profile profile = target.Original;
        if (layer == Layer::Weather && m_bHasWeatherTint)
        {
            std::copy_n(m_ShadowTint, 3, profile.Settings.Grade.ShadowTint);
            profile.OverrideMask |= Core::Rendering::PostProcessFields::ShadowTint;
        }
        if (target.Remaining > 0.0)
        {
            m_Mixer.BlendTo(layer, profile, static_cast<float>(target.Remaining), target.BlendCurve);
        }
        else
        {
            m_Mixer.SetLayer(layer, profile);
        }
    }

    bool PostProcessLayers::SetNamedProfile(Layer layer, AnsiStringView name, float seconds)
    {
        const auto& target = Target(layer);
        if (target.Source && name.data() && name == AnsiStringView(target.Source->Name))
        {
            return true;
        }
        bool created = false;
        auto* source = FindOrLoad(name, &created);
        if (!source)
        {
            return false;
        }
        const bool assigned = source == Target(Layer::Base).Source || source == Target(Layer::Weather).Source;
        if (!created && (!assigned || !source->Source.IsCurrentValid()))
        {
            source->Source.Reload();
        }
        if (!source->Source.IsCurrentValid())
        {
            return false;
        }
        AssignNamedProfile(layer, source, seconds);
        return true;
    }

    void PostProcessLayers::AssignNamedProfile(Layer layer, NamedSource* source, float seconds)
    {
        auto& target = Target(layer);
        target.Source = source;
        target.Original = source->Source.GetProfile();
        target.bAssigned = true;
        target.Remaining = seconds > 0.0f ? seconds : 0.0;
        target.BlendCurve = Curve::SmoothStep;
        ApplyTarget(layer);
    }

    void PostProcessLayers::ClearTarget(Layer layer, float seconds, Curve curve)
    {
        auto& target = Target(layer);
        if (!target.bAssigned)
        {
            return;
        }
        target = LayerTarget{};
        target.Remaining = seconds > 0.0f ? seconds : 0.0;
        target.BlendCurve = curve;
        m_Mixer.BlendOut(layer, seconds, curve);
    }

    bool PostProcessLayers::SetBaseProfile(AnsiStringView name, float seconds)
    {
        return SetNamedProfile(Layer::Base, name, seconds);
    }

    void PostProcessLayers::ClearBaseProfile(float seconds)
    {
        ClearTarget(Layer::Base, seconds, Curve::SmoothStep);
    }

    bool PostProcessLayers::SetWeatherProfile(AnsiStringView name, float weight, float seconds)
    {
        if (!(weight > 0.0f))
        {
            ClearWeather(seconds);
            return true;
        }
        if (!SetNamedProfile(Layer::Weather, name, seconds))
        {
            return false;
        }
        m_Mixer.SetLayerWeight(Layer::Weather, weight);
        return true;
    }

    void PostProcessLayers::ClearWeather(float seconds)
    {
        ClearTarget(Layer::Weather, seconds, Curve::SmoothStep);
    }

    void PostProcessLayers::SetWeatherInputs(const PostProcessWeatherInputs* inputs)
    {
        m_WeatherInputState = inputs ? WeatherInputState::Enabled : WeatherInputState::Disabled;
        if (inputs)
        {
            m_WeatherInputs = *inputs;
        }
    }

    void PostProcessLayers::ResetWeatherMapSource()
    {
        m_PendingWeather = nullptr;
        m_WeatherMapSource.SetSource(m_AssetRoot, "PostProcess/weather.ppmap.json");
        m_InvalidWeatherProfiles.clear();
    }

    PostProcessLayers::NamedSource* PostProcessLayers::UpdateWeatherFromMap(float dt)
    {
        if (m_WeatherMapSource.Poll(dt))
        {
            m_InvalidWeatherProfiles.clear();
        }
        if (m_WeatherInputState == WeatherInputState::Unset)
        {
            return nullptr;
        }

        // 未読時の GetMap() は既定の空の表を返し、解除には既定の 4 秒を使う。
        const auto& map = m_WeatherMapSource.GetMap();
        const auto choice = m_WeatherInputState == WeatherInputState::Enabled && m_WeatherMapSource.HasMap() ?
            EvaluatePostProcessWeatherMap(map, m_WeatherInputs) : PostProcessWeatherChoice{};
        if (!choice.bFound || !(choice.Weight > 0.0f))
        {
            m_PendingWeather = nullptr;
            ClearWeather(map.BlendSeconds);
            return nullptr;
        }

        const auto* current = Target(Layer::Weather).Source;
        if (current && choice.Profile == AnsiStringView(current->Name))
        {
            m_PendingWeather = nullptr;
            m_Mixer.SetLayerWeight(Layer::Weather, choice.Weight);
            return nullptr;
        }
        for (const auto& invalidName : m_InvalidWeatherProfiles)
        {
            if (choice.Profile == AnsiStringView(invalidName))
            {
                m_PendingWeather = nullptr;
                return nullptr;
            }
        }
        bool created = false;
        auto* candidate = FindOrLoad(choice.Profile, &created);
        if (!candidate)
        {
            m_PendingWeather = nullptr;
            if (!IsValidName(choice.Profile))
            {
                m_InvalidWeatherProfiles.emplace_back(choice.Profile);
            }
            return nullptr;
        }

        if (candidate == m_PendingWeather)
        {
            candidate->Source.Poll(dt);
        }
        else if (!created)
        {
            candidate->Source.Reload();
        }
        if (candidate->Source.IsCurrentValid())
        {
            AssignNamedProfile(Layer::Weather, candidate, map.BlendSeconds);
            m_Mixer.SetLayerWeight(Layer::Weather, choice.Weight);
            m_PendingWeather = nullptr;
        }
        else
        {
            m_PendingWeather = candidate;
        }
        return candidate;
    }

    void PostProcessLayers::SetWeatherTint(const float shadowTint[3])
    {
        float tint[3];
        for (size_t i = 0; i < 3; ++i)
        {
            tint[i] = std::isnan(shadowTint[i]) ? 1.0f : std::clamp(shadowTint[i], 0.0f, 4.0f);
        }
        if (m_bHasWeatherTint && std::equal(tint, tint + 3, m_ShadowTint))
        {
            return;
        }
        std::copy_n(tint, 3, m_ShadowTint);
        m_bHasWeatherTint = true;
        ApplyTarget(Layer::Weather);
    }

    void PostProcessLayers::ClearWeatherTint()
    {
        if (m_bHasWeatherTint)
        {
            m_bHasWeatherTint = false;
            ApplyTarget(Layer::Weather);
        }
    }

    void PostProcessLayers::SetShotOverride(const Profile& profile, float seconds, Curve curve, bool bForceSnapOnCut)
    {
        auto& target = Target(Layer::Shot);
        // 明示のカットでは、同じ目標へブレンド中でもその場で確定する。
        const bool snap = bForceSnapOnCut && seconds == 0.0f;
        if (!snap && target.bAssigned && target.Original == profile)
        {
            return;
        }
        target.Original = profile;
        target.bAssigned = true;
        target.Remaining = seconds > 0.0f ? seconds : 0.0;
        target.BlendCurve = curve;
        ApplyTarget(Layer::Shot);
    }

    void PostProcessLayers::ClearShotOverride(float seconds, Curve curve)
    {
        // カットやリセットでは、既に解除へ向かっているショットも即時に外す。
        if (seconds == 0.0f && !Target(Layer::Shot).bAssigned && m_Mixer.IsTransitioning(Layer::Shot))
        {
            Target(Layer::Shot) = LayerTarget{};
            m_Mixer.ClearLayer(Layer::Shot);
            return;
        }
        ClearTarget(Layer::Shot, seconds, curve);
    }

    void PostProcessLayers::Advance(float unscaledDt)
    {
        const float dt = unscaledDt > 0.0f ? unscaledDt : 0.0f;
        const auto* polledWeather = UpdateWeatherFromMap(dt);
        const NamedSource* polledLayer = nullptr;
        for (const auto layer : {Layer::Base, Layer::Weather})
        {
            auto& target = Target(layer);
            auto* source = target.Source;
            if (!source)
            {
                continue;
            }
            if (source != polledWeather && source != polledLayer)
            {
                source->Source.Poll(dt);
                polledLayer = source;
            }
            // 別のレイヤーが先に読み直した場合も、最後の正常値を取り込む。
            const auto& profile = source->Source.GetProfile();
            if (target.Original != profile)
            {
                target.Original = profile;
                ApplyTarget(layer);
            }
        }

        m_Mixer.Advance(dt);
        for (auto& target : m_Targets)
        {
            target.Remaining = target.Remaining > dt ? target.Remaining - dt : 0.0;
        }
    }

    const Core::Rendering::PostProcessSettings& PostProcessLayers::GetOutput() const
    {
        return m_Mixer.GetOutput();
    }

    bool PostProcessLayers::IsLayerActive(Layer layer) const
    {
        return m_Mixer.IsLayerActive(layer);
    }

    bool PostProcessLayers::HasActiveLayer() const
    {
        return IsLayerActive(Layer::Base) || IsLayerActive(Layer::Weather) || IsLayerActive(Layer::Shot);
    }

    void PostProcessLayers::Reset()
    {
        ResetWeatherMapSource();
        m_WeatherInputState = WeatherInputState::Unset;
        m_WeatherInputs = {};
        m_Mixer = {};
        for (auto& target : m_Targets)
        {
            target = LayerTarget{};
        }
        m_Sources.clear();
        m_bHasWeatherTint = false;
    }
}
