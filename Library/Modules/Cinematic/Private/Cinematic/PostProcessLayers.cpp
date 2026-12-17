// GameThread 専用。Base → Weather → Shot（最上段）の順に重ね、全部空なら bValid=false を返す。
#include "Cinematic/PostProcessLayers.h"

#include "Asset/AssetFileReader.h"
#include "Asset/TextAssetReloadTracker.h"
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
        ResetLocationTracker();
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
        ResetLocationTracker();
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

    bool PostProcessLayers::TryGetProfile(AnsiStringView name, Profile& outProfile)
    {
        // 毎フレームの照会で不正な名前への警告が繰り返されないよう、報告は呼び出し側に任せる。
        if (!IsValidName(name))
        {
            return false;
        }
        const auto* source = FindOrLoad(name);
        if (!source || !source->Source.IsCurrentValid())
        {
            return false;
        }
        outProfile = source->Source.GetProfile();
        return true;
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
        if (target.Source && name.data() && name == AnsiStringView(target.Source->Name) && target.Source->Source.IsCurrentValid())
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

    void PostProcessLayers::ResetLocationTracker()
    {
        constexpr char path[] = "PostProcess/locations.pplocations.json";
        m_bLocationReadFailed = false;
        m_LocationTracker = Core::Container::MakeUnique<Core::Asset::TextAssetReloadTracker>(m_AssetRoot);
        if (!m_LocationTracker->SetPath(path))
        {
            m_LocationTracker.reset();
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION load_failed=1 path=%s 場所の表のパスが不正です", path);
        }
    }

    bool PostProcessLayers::PollLocationTable(double deltaSeconds)
    {
        if (!m_LocationTracker)
        {
            return false;
        }
        using Core::Asset::TextAssetPollResult;
        Core::Asset::AssetBlob blob;
        const auto result = m_LocationTracker->Poll(deltaSeconds, blob);
        if (result == TextAssetPollResult::ReadFailed)
        {
            if (!m_bLocationReadFailed)
            {
                NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION load_failed=1 path=%s 場所の表を読めないため以前の表を保持します",
                    m_LocationTracker->GetPath().c_str());
                m_bLocationReadFailed = true;
            }
            return false;
        }
        if (result == TextAssetPollResult::Unchanged || result == TextAssetPollResult::Changed)
        {
            m_bLocationReadFailed = false;
        }
        if (result != TextAssetPollResult::Changed)
        {
            return false;
        }
        Core::Container::String error;
        if (!ParsePostProcessLocationTableJson(blob.GetSpan(), m_LocationTable, error))
        {
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION invalid=1 path=%s 場所の表が不正なため以前の表を保持します。%s",
                m_LocationTracker->GetPath().c_str(), error.c_str());
            return false;
        }
        return true;
    }

    void PostProcessLayers::EnterLocation(Core::GameMode::GameModeId mode)
    {
        PollLocationTable(0.0);
        m_LocationModes.push_back(mode);
        ReapplyLocation(true);
    }

    void PostProcessLayers::LeaveLocation(Core::GameMode::GameModeId mode)
    {
        PollLocationTable(0.0);
        for (auto it = m_LocationModes.end(); it != m_LocationModes.begin();)
        {
            if (*--it == mode)
            {
                m_LocationModes.erase(it);
                ReapplyLocation(false);
                return;
            }
        }
    }

    void PostProcessLayers::ResumeLocation(Core::GameMode::GameModeId mode)
    {
        PollLocationTable(0.0);
        if (std::find(m_LocationModes.begin(), m_LocationModes.end(), mode) == m_LocationModes.end())
        {
            m_LocationModes.push_back(mode);
        }
        ReapplyLocation(true);
    }

    void PostProcessLayers::ReapplyLocation(bool bExplicit)
    {
        // 表にないモードは、その下の場所の基盤を引き継ぐ。
        for (auto it = m_LocationModes.rbegin(); it != m_LocationModes.rend(); ++it)
        {
            const auto* entry = FindPostProcessLocation(m_LocationTable, *it);
            if (!entry)
            {
                continue;
            }
            if (!bExplicit && m_LocationProfile == entry->Profile)
            {
                m_LocationOwner = *it;
                m_LocationBlendSeconds = entry->BlendSeconds;
                return;
            }
            if (SetBaseProfile(entry->Profile, entry->BlendSeconds))
            {
                m_LocationProfile = entry->Profile;
                m_LocationOwner = *it;
                m_LocationBlendSeconds = entry->BlendSeconds;
                return;
            }

            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION apply_failed=1 mode=%s profile=%s 場所の基盤を適用できません",
                entry->Mode.c_str(), entry->Profile.c_str());
            if (m_LocationProfile.empty())
            {
                return;
            }
            // 基盤を置いたモードが積みと表の両方に残っていれば、最後に読めた値を保つ。
            if (std::find(m_LocationModes.begin(), m_LocationModes.end(), m_LocationOwner) != m_LocationModes.end() &&
                FindPostProcessLocation(m_LocationTable, m_LocationOwner))
            {
                return;
            }
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION cleared_on_failure=1 mode=%s profile=%s 切り替えに失敗したため、場所の基盤を解除します",
                m_LocationOwner.ToString().c_str(), m_LocationProfile.c_str());
            break;
        }
        if (!m_LocationProfile.empty())
        {
            ClearBaseProfile(m_LocationBlendSeconds);
            m_LocationProfile.clear();
            m_LocationOwner = {};
            m_LocationBlendSeconds = 0.0f;
        }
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
        if (PollLocationTable(dt))
        {
            ReapplyLocation(false);
        }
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
        ResetLocationTracker();
        m_LocationTable = {};
        m_LocationModes.clear();
        m_LocationProfile.clear();
        m_LocationOwner = {};
        m_LocationBlendSeconds = 0.0f;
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
