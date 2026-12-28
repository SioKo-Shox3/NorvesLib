// EnvironmentSystem.cpp 専用。開発ビルドで気象と雨の調整項目を登録する。
#pragma once

#include "Debug/TuningRegistry.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonDocument.h"

namespace NorvesLib::Core::Environment
{
    namespace
    {
        constexpr EnvironmentFieldMask TuningWeatherMask =
            EnvironmentFieldBit(EEnvironmentField::RainIntensity) |
            EnvironmentFieldBit(EEnvironmentField::CloudCover) |
            EnvironmentFieldBit(EEnvironmentField::CloudLayerCoverage) |
            EnvironmentFieldBit(EEnvironmentField::WindBaseSpeed) |
            EnvironmentFieldBit(EEnvironmentField::WindGustStrength) |
            EnvironmentFieldBit(EEnvironmentField::FogDensityAtBaseHeight) |
            EnvironmentFieldBit(EEnvironmentField::Wetness);

        Container::String TuningText(Container::Span<const uint8_t> bytes)
        {
            Container::String text;
            text.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return text;
        }

        template<typename Settings>
        bool TryReloadTuning(const Container::String& path, bool (*parse)(const Container::String&, Settings&),
            Settings& current, Settings& editing)
        {
            Container::VariableArray<uint8_t> bytes;
            if (!Platform::ReadFileBytes(path, bytes).bSuccess)
            {
                return false;
            }
            Container::Span<const uint8_t> content(bytes);
            if (content.size() >= 3 && content[0] == 0xef && content[1] == 0xbb && content[2] == 0xbf)
            {
                content = content.subspan(3);
            }

            // 解析に失敗すると出力先に既定値が入るため、成功するまで現在値と編集用の写しを保つ。
            Settings loaded;
            if (!parse(TuningText(content), loaded))
            {
                return false;
            }
            current = loaded;
            editing = loaded;
            return true;
        }

        // 登録、画面での変更の検査、保存候補の照合に同じ欄を使う。
        struct TuningField
        {
            Container::String Name;
            float& Value;
            float Min;
            float Max;
            Container::String Unit;
            Container::String Label;
            const char* Section = nullptr;
            const char* Key = nullptr;
            uint32_t Layer = Rendering::RainCurtainLayerCount;

            void Register(Debug::TuningGroup& group) const
            {
                group.Float(Name, &Value, Min, Max, Unit, Label);
                if (Section)
                {
                    Container::String path = Container::String(Section) + "." + Key;
                    if (Layer < Rendering::RainCurtainLayerCount)
                    {
                        path += Container::String("[") + static_cast<char>('0' + Layer) + "]";
                    }
                    group.Key(path);
                }
            }

            bool Matches(JsonValue root) const
            {
                const auto section = Section ? root.FindMember(Section) : root;
                if (!section.IsValid())
                {
                    return true;
                }
                if (!section.IsObject())
                {
                    return false;
                }
                auto number = section.FindMember(Section ? Key : Name.c_str());
                if (!number.IsValid())
                {
                    return true;
                }
                if (Layer < Rendering::RainCurtainLayerCount)
                {
                    if (number.GetArraySize() != Rendering::RainCurtainLayerCount)
                    {
                        return false;
                    }
                    number = number.GetArrayElement(Layer);
                }
                return number.IsNumber() && static_cast<float>(number.AsNumber()) == Value;
            }
        };

        constexpr auto BindRainValues = [](Rendering::RainTuning& rain, const auto& bind)
        {
            bind({"nearBoxHalfWidthMeters", rain.NearBoxHalfWidthMeters, 0.5f, 64.0f, "m", "近距離の雨の範囲（幅の半分）",
                "near", "boxHalfWidthMeters"});
            bind({"nearBoxHeightMeters", rain.NearBoxHeightMeters, 0.5f, 64.0f, "m", "近距離の雨の範囲（高さ）",
                "near", "boxHeightMeters"});
            bind({"nearFallSpeedMinMetersPerSecond", rain.NearFallSpeedMinMetersPerSecond, 0.5f, 30.0f, "m/s", "落下速度の下限",
                "near", "fallSpeedMinMetersPerSecond"});
            bind({"nearFallSpeedMaxMetersPerSecond", rain.NearFallSpeedMaxMetersPerSecond, 0.5f, 30.0f, "m/s", "落下速度の上限",
                "near", "fallSpeedMaxMetersPerSecond"});
            bind({"nearActiveFractionMax", rain.NearActiveFractionMax, 0.0f, 1.0f, {}, "表示する雨粒の割合の上限",
                "near", "activeFractionMax"});
            bind({"nearActiveFractionExponent", rain.NearActiveFractionExponent, 0.25f, 4.0f, {}, "雨粒の割合を決める指数",
                "near", "activeFractionExponent"});
            bind({"nearOpacityMax", rain.NearOpacityMax, 0.0f, 1.0f, {}, "雨粒の不透明度の上限",
                "near", "opacityMax"});
            bind({"nearOpacityExponent", rain.NearOpacityExponent, 0.25f, 4.0f, {}, "雨粒の不透明度を決める指数",
                "near", "opacityExponent"});
            bind({"nearThicknessMinMeters", rain.NearThicknessMinMeters, 0.0001f, 0.05f, "m", "雨粒の太さの下限",
                "near", "thicknessMinMeters"});
            bind({"nearThicknessMaxMeters", rain.NearThicknessMaxMeters, 0.0001f, 0.05f, "m", "雨粒の太さの上限",
                "near", "thicknessMaxMeters"});
            bind({"streakShutterSeconds", rain.StreakShutterSeconds, 0.0f, 0.25f, "秒", "雨の筋の露光時間",
                "near", "streakShutterSeconds"});

            for (uint32_t i = 0; i < Rendering::RainCurtainLayerCount; ++i)
            {
                const Container::String index(1, static_cast<char>('0' + i));
                const Container::String layer = Container::String("遠景の雨 第") + static_cast<char>('1' + i) + "層の";
                bind({"layerDistanceMeters" + index, rain.CurtainLayerDistanceMeters[i], 1.0f, 2000.0f, "m", layer + "距離",
                    "curtain", "layerDistanceMeters", i});
                bind({"layerOpacityMax" + index, rain.CurtainLayerOpacityMax[i], 0.0f, 1.0f, {}, layer + "不透明度の上限",
                    "curtain", "layerOpacityMax", i});
                bind({"layerScrollSpeed" + index, rain.CurtainLayerScrollSpeed[i], 0.0f, 100.0f, "倍", layer + "移動速度",
                    "curtain", "layerScrollSpeed", i});
            }
            bind({"curtainOpacityExponent", rain.CurtainOpacityExponent, 0.25f, 4.0f, {}, "遠景の雨の不透明度を決める指数",
                "curtain", "opacityExponent"});
            bind({"curtainShearFactor", rain.CurtainShearFactor, 0.0f, 4.0f, "倍", "風による遠景の雨の傾き",
                "curtain", "shearFactor"});
            bind({"fogBoostMaxDensity", rain.FogBoostMaxDensity, 0.0f, 1.0f, "1/m", "雨で増える霧の密度の上限",
                "fog", "boostMaxDensity"});
            bind({"fogBoostExponent", rain.FogBoostExponent, 0.25f, 4.0f, {}, "霧の密度の増分を決める指数",
                "fog", "boostExponent"});
        };

        // 保存時だけ、画面に出していない近距離の雨の設定も照合する。
        constexpr auto BindRainValuesForSave = [](Rendering::RainTuning& rain, const auto& bind)
        {
            BindRainValues(rain, bind);
            bind({.Value = rain.NearFadeZeroMeters, .Section = "near", .Key = "fadeZeroMeters"});
            bind({.Value = rain.NearFadeFullMeters, .Section = "near", .Key = "fadeFullMeters"});
            bind({.Value = rain.NearFallSpeedVariation, .Section = "near", .Key = "fallSpeedVariation"});
            for (uint32_t i = 0; i < Rendering::RainCurtainLayerCount; ++i)
            {
                bind({.Value = rain.NearColorScale[i], .Section = "near", .Key = "colorScale", .Layer = i});
            }
        };

        constexpr auto BindSplashValues = [](RainSplashBudgetSettings& splash, const auto& bind)
        {
            bind({"maxSplashesPerSecond", splash.MaxSplashesPerSecond, 0.0f, 16000.0f, "組/秒", "しぶきの発生数の上限"});
            bind({"maxAliveSplashes", splash.MaxAliveSplashes, 0.0f, 8000.0f, "個", "同時に表示するしぶきの上限"});
            bind({"grassDensityForMinScale", splash.GrassDensityForMinScale, 0.001f, 4.0f, {}, "発生率が最小になる草の密度"});
            bind({"grassMinScale", splash.GrassMinScale, 0.0f, 1.0f, "倍", "草むらでの発生率の最小倍率"});
            bind({"canopyMinClearanceMeters", splash.CanopyMinClearanceMeters, 0.0f, 12.0f, "m", "滴りに必要な地面からの高さ"});
            bind({"canopyDripsPerSecondAtFullRain", splash.CanopyDripsPerSecondAtFullRain, 0.0f, 120.0f, "滴/秒", "樹冠からの滴り（最大雨量時）"});
        };

        // 読み込みに成功しても、不正な値の組はまとめて既定値に戻る。保存候補にある欄を読み込み結果と比べる。
        template<typename Settings>
        bool ValidateTuning(Container::Span<const uint8_t> bytes, bool (*parse)(const Container::String&, Settings&),
            const auto& bind)
        {
            Settings loaded;
            JsonDocument candidate;
            if (!parse(TuningText(bytes), loaded) || !JsonDocument::TryParseUtf8(bytes, candidate))
            {
                return false;
            }
            bool bMatches = true;
            bind(loaded, [&](const TuningField& field)
            {
                bMatches &= field.Matches(candidate.GetRoot());
            });
            return bMatches;
        }

        bool MatchesEditedValues(const Debug::TuningGroup& group, auto sanitized, const auto& bind)
        {
            bool bMatches = true;
            bind(sanitized, [&](const TuningField& field)
            {
                const auto* item = group.FindItem(field.Name);
                bMatches &= item && item->Float.Value && *item->Float.Value == field.Value;
            });
            return bMatches;
        }
    } // 無名名前空間

    void EnvironmentSystem::SyncEnvironmentTuning()
    {
        if (!m_Tuning.pEnvironment)
        {
            return;
        }
        const auto& state = GetState();
        if (!m_Tuning.bClockHeld)
        {
            m_Tuning.ClockHours = state.TimeOfDayHours;
        }
        if (!m_Tuning.bWeatherHeld)
        {
            m_Tuning.Weather = state;
        }
    }

    bool EnvironmentSystem::ApplyEnvironmentTuning()
    {
        bool bAccepted = true;
        if (m_Tuning.bClockHeld)
        {
            if (!HoldClock(m_Tuning.ClockHours))
            {
                m_Tuning.bClockHeld = false;
                bAccepted = false;
            }
        }
        else
        {
            ReleaseClock();
        }

        if (m_Tuning.bWeatherHeld)
        {
            EnvironmentTarget target;
            target.Mask = TuningWeatherMask;
            target.Values = m_Tuning.Weather;
            PushOverride(TuningWeatherOverrideScope, target);
        }
        else
        {
            PopOverride(TuningWeatherOverrideScope);
        }
        return bAccepted;
    }

    void EnvironmentSystem::RegisterTuning()
    {
        if (!m_bEnabled || !Engine::GEngine)
        {
            return;
        }
        auto& registry = Engine::GEngine->GetTuningRegistry();
        m_Tuning.pEnvironment = registry.RegisterGroup("environment");
        if (auto* group = m_Tuning.pEnvironment)
        {
            SyncEnvironmentTuning();
            auto& weather = m_Tuning.Weather;
            group->SetLabel("時刻と天候の固定");
            group->Bool("clockHeld", &m_Tuning.bClockHeld, "時刻を止める");
            group->Float("clockHours", &m_Tuning.ClockHours, 0.0f, 24.0f, "時", "時刻");
            group->Bool("weatherHeld", &m_Tuning.bWeatherHeld, "天候を固定する");
            group->Float("rainIntensity", &weather.RainIntensity, 0.0f, 1.0f, {}, "雨の強さ");
            group->Float("cloudCover", &weather.CloudCover, 0.0f, 1.0f, {}, "空の曇り具合");
            group->Float("cloudLayerCoverage", &weather.CloudLayerCoverage, 0.0f, 1.0f, {}, "雲の層が空を覆う割合");
            group->Float("windSpeed", &weather.WindBaseSpeed, 0.0f, 100.0f, "m/s", "平均風速");
            group->Float("windGust", &weather.WindGustStrength, 0.0f, 1.0f, {}, "突風の強さ");
            group->Float("fogDensity", &weather.FogDensityAtBaseHeight, 0.0f, 0.2f, "1/m", "基準高度での霧の密度");
            group->Float("wetness", &weather.Wetness, 0.0f, 1.0f, {}, "地面の濡れ具合");
            group->SetChangedHandler([this] { return ApplyEnvironmentTuning(); });
        }

        m_Tuning.Rain = m_RainTuning;
        m_Tuning.pRain = registry.RegisterGroup("rain", Debug::TuningSource{
            Rendering::DefaultRainTuningPath,
            [](Container::Span<const uint8_t> bytes)
            {
                return ValidateTuning(bytes, Rendering::TryLoadRainTuningFromJsonText, BindRainValuesForSave);
            },
            [this]
            {
                if (!TryReloadTuning(Rendering::DefaultRainTuningPath, Rendering::TryLoadRainTuningFromJsonText,
                    m_RainTuning, m_Tuning.Rain))
                {
                    return false;
                }
                m_bRainTuningPublishPending = true;
                return true;
            }});
        if (auto* group = m_Tuning.pRain)
        {
            group->SetLabel("雨");
            BindRainValues(m_Tuning.Rain, [group](const TuningField& field) { field.Register(*group); });
            group->SetChangedHandler([this, group]
            {
                if (!MatchesEditedValues(*group, Rendering::SanitizeRainTuning(m_Tuning.Rain), BindRainValues))
                {
                    m_Tuning.Rain = m_RainTuning;
                    return false;
                }
                m_RainTuning = m_Tuning.Rain;
                m_bRainTuningPublishPending = true;
                return true;
            });
        }

        m_Tuning.Splash = m_RainSplashBudget;
        m_Tuning.pSplash = registry.RegisterGroup("rain_splash", Debug::TuningSource{
            DefaultRainSplashBudgetPath,
            [](Container::Span<const uint8_t> bytes)
            {
                return ValidateTuning(bytes, TryLoadRainSplashBudgetFromJsonText, BindSplashValues);
            },
            [this]
            {
                return TryReloadTuning(DefaultRainSplashBudgetPath, TryLoadRainSplashBudgetFromJsonText,
                    m_RainSplashBudget, m_Tuning.Splash);
            }});
        if (auto* group = m_Tuning.pSplash)
        {
            group->SetLabel("雨のしぶきの予算");
            BindSplashValues(m_Tuning.Splash, [group](const TuningField& field) { field.Register(*group); });
            group->SetChangedHandler([this, group]
            {
                if (!MatchesEditedValues(*group, SanitizeRainSplashBudgetSettings(m_Tuning.Splash), BindSplashValues))
                {
                    m_Tuning.Splash = m_RainSplashBudget;
                    return false;
                }
                m_RainSplashBudget = m_Tuning.Splash;
                return true;
            });
        }
    }

    void EnvironmentSystem::UnregisterTuning()
    {
        Debug::TuningGroup* const groups[] = {m_Tuning.pEnvironment, m_Tuning.pRain, m_Tuning.pSplash};
        for (auto* group : groups)
        {
            if (group && Engine::GEngine)
            {
                Engine::GEngine->GetTuningRegistry().UnregisterGroup(group);
            }
        }
        m_Tuning = {};
    }
} // 名前空間 NorvesLib::Core::Environment
