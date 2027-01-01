// 風の時刻を描画とそろえ、気象、風、樹冠が覆う面積の割合、足元の草の密度を環境音に渡す。
#include "AmbienceEnvironmentSource.h"

#include "Audio/IAudioModule.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Module/ModuleRegistry.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Rendering/RenderingCoordinator.h"
#include "Rendering/SceneProxy.h"
#include "Scatter/ScatterSystem.h"
#include "Vegetation/GrassField.h"
#include "Vegetation/Vegetation.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace Rendering = NorvesLib::Core::Rendering;

    namespace
    {
        constexpr float FogReferenceDistanceMeters = 100.0f; // 霧による減衰を求める仮の基準距離。

        AudioModule::AudioEnvironmentSample BuildSample(const AmbienceEnvironmentInputs& inputs,
                                                        const Rendering::WindParameters* cachedWind)
        {
            AudioModule::AudioEnvironmentSample sample{};
            Rendering::WindParameters wind{};
            if (inputs.Environment && inputs.Environment->IsEnabled())
            {
                const auto& state = inputs.Environment->GetState();
                sample.Rain = state.RainIntensity;
                sample.Wetness = state.Wetness;
                sample.CloudCover = state.CloudCover;
                sample.TimeOfDayHours = state.TimeOfDayHours;
                sample.Fog = std::clamp(1.0f - std::exp(-state.FogDensityAtBaseHeight * FogReferenceDistanceMeters), 0.0f, 1.0f);
                wind = cachedWind ? *cachedWind : Rendering::SanitizeWindParameters(inputs.Environment->Resolve().Wind);
            }
            else if (inputs.SceneWind)
            {
                wind = Rendering::SanitizeWindParameters(*inputs.SceneWind);
            }

            if (wind.bEnabled && std::isfinite(inputs.GameTimeSeconds))
            {
                const auto& listener = inputs.ListenerPosition;
                const bool bValid = inputs.bHasListener && std::isfinite(listener.x) && std::isfinite(listener.z);
                const auto position = bValid ? listener : NorvesLib::Math::Vector3{};
                const float time = Rendering::WindClockSeconds(inputs.GameTimeSeconds);
                const auto velocity = Rendering::EvaluateWind(wind, position, time);
                sample.WindSpeed = std::hypot(velocity.x, velocity.z);

                float dirX = 0.0f;
                float dirZ = 0.0f;
                Rendering::WindDirectionXZ(wind, dirX, dirZ);
                const float gust = Rendering::WindGustNoise(wind, dirX, dirZ, position.x, position.z, time);
                sample.WindGust = std::clamp(wind.GustStrength * gust, 0.0f, 1.0f);
            }

            if (inputs.Scatter && inputs.bHasListener)
            {
                sample.CanopyDensity = inputs.Scatter->SampleCanopyDensity(inputs.ListenerPosition, inputs.CanopySettings);
            }

            if (inputs.GrassField && inputs.bHasGrassProbe)
            {
                const auto& position = inputs.GrassProbePosition;
                const auto grass = inputs.GrassField->Sample(position.x, position.z);
                if (grass.bValid)
                {
                    sample.GrassDensity = grass.Density;
                }
            }
            return sample;
        }
    } // 無名名前空間

    AudioModule::AudioEnvironmentSample BuildAmbienceEnvironmentSample(const AmbienceEnvironmentInputs& inputs)
    {
        return BuildSample(inputs, nullptr);
    }

    AmbienceWindClock::AmbienceWindClock(Core::Engine::Engine& engine)
        : m_Engine(engine)
    {
    }

    void AmbienceWindClock::Update()
    {
        // 描画の累積値は非公開。AdvanceGameTime と同じ World の経過秒を、ポーズ中は 0 として一度だけ積む。
        const auto serial = m_Engine.GetFixedStepFrameTiming().Serial;
        if (serial == m_LastSimulationSerial)
        {
            return;
        }
        m_LastSimulationSerial = serial;
        const auto& capture = m_Engine.GetDeterministicCapture();
        if (capture.IsEnabled())
        {
            // 描画は起点を戻した最初のフレームにも固定刻みを加える。
            const auto frames = capture.IsEpochActive() ? capture.GetEpochFrames() : m_Engine.GetFrameCount();
            m_GameTimeSeconds = (static_cast<double>(frames) + 1.0) * Core::Engine::DeterministicCapture::FixedDeltaSeconds;
            return;
        }
        m_GameTimeSeconds += static_cast<double>(m_Engine.GetTimeSystem().GetFrameTimes().World);
    }

    AmbienceEnvironmentSource::AmbienceEnvironmentSource(Core::Engine::Engine& engine, AmbienceWindClock& clock)
        : m_Engine(engine), m_Clock(clock)
    {
    }

    void AmbienceEnvironmentSource::SetGrassProbe(Core::EntityHandle entity)
    {
        m_GrassProbe = entity;
    }

    void AmbienceEnvironmentSource::ClearGrassProbe()
    {
        m_GrassProbe = Core::EntityHandle::Invalid();
    }

    void AmbienceEnvironmentSource::SetCanopyDensitySettings(const Rendering::CanopyDensitySettings& settings)
    {
        m_CanopySettings = settings;
    }

    AudioModule::AudioEnvironmentSample AmbienceEnvironmentSource::SampleEnvironment() const
    {
        m_Clock.Update();
        const auto& engine = m_Engine;
        const auto& environment = engine.GetEnvironment();
        AmbienceEnvironmentInputs inputs;
        inputs.Environment = &environment;
        inputs.Scatter = &engine.GetScatterSystem();
        inputs.CanopySettings = m_CanopySettings;
        inputs.GameTimeSeconds = m_Clock.GetSeconds();
        const auto* audio = AudioModule::FindAudioModule(Core::Module::GetModuleRegistry());
        AudioModule::AudioListenerState listener;
        if (audio && audio->TryGetResolvedListener(listener))
        {
            inputs.ListenerPosition = listener.Position;
            inputs.bHasListener = true;
        }
        else
        {
            const auto& camera = m_Engine.GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
            if (camera.IsValid())
            {
                inputs.ListenerPosition = {camera.PositionX, camera.PositionY, camera.PositionZ};
                inputs.bHasListener = true;
            }
        }

        inputs.GrassField = engine.GetVegetation().GetGrassField();
        if (const auto* entity = engine.GetWorld().ResolveEntityHandle(m_GrassProbe))
        {
            inputs.GrassProbePosition = entity->GetWorldTransform().position;
            inputs.bHasGrassProbe = true;
        }

        if (!environment.IsEnabled())
        {
            inputs.SceneWind = &m_Engine.GetRenderWorld().GetRenderingCoordinator().GetWindParameters();
            return BuildAmbienceEnvironmentSample(inputs);
        }

        const auto& state = environment.GetState();
        const auto& sceneWind = environment.GetSceneBase().Wind;
        const WindInputs windInputs{
            {std::bit_cast<uint32_t>(state.WindDirectionYawDegrees), std::bit_cast<uint32_t>(state.WindBaseSpeed),
             std::bit_cast<uint32_t>(state.WindGustStrength)},
            {std::bit_cast<uint32_t>(sceneWind.GustFrequencyHz), std::bit_cast<uint32_t>(sceneWind.GustScaleMeters),
             std::bit_cast<uint32_t>(sceneWind.Turbulence)},
            sceneWind.bEnabled
        };
        if (!m_bHasCachedWind || windInputs != m_CachedInputs)
        {
            m_CachedWind = Rendering::SanitizeWindParameters(environment.Resolve().Wind);
            m_CachedInputs = windInputs;
            m_bHasCachedWind = true;
        }
        return BuildSample(inputs, &m_CachedWind);
    }
} // 名前空間 Game::Gameplay::Audio
