// 環境トラックで指定された欄だけを上書きし、終了時に解除する。
#include "CutsceneEnvironment.h"

#include "Cinematic/TimelineEvaluator.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>

namespace Game::Cutscene
{
    using namespace NorvesLib::Core::Environment;

    namespace
    {
        // GameThread で再生ごとに通し番号を割り当て、識別子の上位 16 ビットを 'CU' に固定する。
        static uint32_t s_Serial = 0;
    }

    CutsceneEnvironment::CutsceneEnvironment(NorvesLib::Core::Engine::Engine& engine)
        : m_Engine(engine),
          m_Scope(0x43550000u | (s_Serial++ & 0xFFFFu))
    {
    }

    CutsceneEnvironment::~CutsceneEnvironment()
    {
        Clear();
    }

    void CutsceneEnvironment::Apply(const NorvesLib::Modules::Cinematic::EvaluatedEnv& env)
    {
        if (!env.bHasSunAltitude && !env.bHasSunAzimuth && !env.bHasFog &&
            !env.bHasTimeOfDay && !env.bHasRainIntensity && !env.bHasCloudCover)
        {
            Clear();
            return;
        }

        auto& environment = m_Engine.GetEnvironment();
        if (!environment.IsEnabled())
        {
            // Disable で上書きの層はすべて外れている。
            m_bPushed = false;
#if NORVES_ENABLE_LOGGING
            if (!m_bWarnedDisabled)
            {
                m_bWarnedDisabled = true;
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ENV stage=disabled 環境システムが無効のため、環境トラックを適用できません。");
            }
#endif
            return;
        }

        EnvironmentTarget target;
        if (env.bHasSunAltitude && std::isfinite(env.SunAltitudeDegrees))
        {
            target.Values.SunAltitudeDegrees = env.SunAltitudeDegrees;
            target.Mask |= EnvironmentFieldBit(EEnvironmentField::SunAltitude);
        }
        if (env.bHasSunAzimuth && std::isfinite(env.SunAzimuthDegrees))
        {
            target.Values.SunAzimuthDegrees = env.SunAzimuthDegrees;
            target.Mask |= EnvironmentFieldBit(EEnvironmentField::SunAzimuth);
        }
        if (env.bHasFog && std::isfinite(env.Fog))
        {
            // 前フレームの倍率が重ならないよう、上書き前の密度を使う。
            const float density = environment.GetBaseState().FogDensityAtBaseHeight * env.Fog;
            if (std::isfinite(density))
            {
                target.Values.FogDensityAtBaseHeight = density;
                target.Mask |= EnvironmentFieldBit(EEnvironmentField::FogDensityAtBaseHeight);
            }
        }
        if (env.bHasTimeOfDay && std::isfinite(env.TimeOfDayHours))
        {
            float hours = std::fmod(env.TimeOfDayHours, 24.0f);
            if (hours < 0.0f)
            {
                hours += 24.0f;
            }
            // 0 に近い負数に 24 を足すと、丸めで 24 になることがある。
            target.Values.TimeOfDayHours = hours < 24.0f ? hours : 0.0f;
            target.Mask |= EnvironmentFieldBit(EEnvironmentField::TimeOfDayHours);
        }
        if (env.bHasRainIntensity && std::isfinite(env.RainIntensity))
        {
            target.Values.RainIntensity = std::clamp(env.RainIntensity, 0.0f, 1.0f);
            target.Mask |= EnvironmentFieldBit(EEnvironmentField::RainIntensity);
        }
        if (env.bHasCloudCover && std::isfinite(env.CloudCover))
        {
            target.Values.CloudCover = std::clamp(env.CloudCover, 0.0f, 1.0f);
            target.Mask |= EnvironmentFieldBit(EEnvironmentField::CloudCover);
        }

        if (target.Mask == 0)
        {
            Clear();
            return;
        }

        if (environment.PushOverride(m_Scope, target))
        {
            m_bPushed = true;
        }
#if NORVES_ENABLE_LOGGING
        else if (!m_bWarnedPushFailed)
        {
            m_bWarnedPushFailed = true;
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ENV stage=push_failed カットシーンの環境を上書きできませんでした。");
        }
#endif
    }

    void CutsceneEnvironment::Clear()
    {
        if (!m_bPushed)
        {
            return;
        }

        m_bPushed = false;
        auto& environment = m_Engine.GetEnvironment();
        if (environment.IsEnabled())
        {
            environment.PopOverride(m_Scope);
        }
    }
} // namespace Game::Cutscene
