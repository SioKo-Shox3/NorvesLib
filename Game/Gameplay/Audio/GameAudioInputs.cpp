// 既定の音声定義を読み込み、地表と環境の入力を音声モジュールに貸し出す。
#include "GameAudioInputs.h"

#include "AmbienceEnvironmentSource.h"
#include "TerrainSurfaceQuery.h"
#include "Asset/AssetSystem.h"
#include "Audio/IAudioModule.h"
#include "Component/AnimatorComponent.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"
#include "Object/World.h"

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;

    namespace
    {
        template <typename System, typename Report>
        bool ReloadDefinition(const Core::Asset::AssetSystem& assets, System* system, const char* kind,
                              const char* path, uint32_t Report::*count)
        {
            if (!system)
            {
                return true;
            }

            const auto resolved = assets.ResolveAsset(path, Core::Asset::AssetKind::Raw);
            if (!resolved.Succeeded())
            {
                LOG_WARNING("AUDIO_DATA load=failed kind=%s path=%s reason=asset_resolve status=%u detail=%s",
                            kind, path, static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
                return false;
            }

            Report report;
            const auto result = system->Reload(resolved.Blob.GetSpan(), report);
            if (result == AudioModule::AudioResult::Success)
            {
                LOG_INFO("AUDIO_DATA load=ok kind=%s path=%s count=%u", kind, path, report.*count);
                return true;
            }

#if NORVES_ENABLE_LOGGING
            LOG_WARNING("AUDIO_DATA load=failed kind=%s path=%s reason=reload result=%u",
                        kind, path, static_cast<uint32_t>(result));
            for (const auto& diagnostic : report.Diagnostics)
            {
                LOG_WARNING("AUDIO_DATA kind=%s path=%s reason=%u field=%s detail=%s", kind, path,
                            static_cast<uint32_t>(diagnostic.Reason), diagnostic.Path.c_str(), diagnostic.Detail.c_str());
            }
#endif
            return false;
        }
    } // 無名名前空間

    struct GameAudioInputs::Inputs
    {
        explicit Inputs(Core::Engine::Engine& engine)
            : World(engine.GetWorld()), Source(engine), Query(engine) {}

        Core::World& World;
        AmbienceEnvironmentSource Source;
        TerrainSurfaceQuery Query;
        // 解除時に同じ貸し出し先かを照合するためだけに記録する。
        AudioModule::IFootstepSystem* Footsteps = nullptr;
        AudioModule::IAmbienceMixer* Ambience = nullptr;
    };

    GameAudioInputs::GameAudioInputs() = default;

    GameAudioInputs::~GameAudioInputs()
    {
        Uninstall();
    }

    bool GameAudioInputs::Install(AudioModule::IAudioModule& audio, Core::Engine::Engine& engine,
                                  const Core::Asset::AssetSystem& assets)
    {
        Uninstall();

        auto* footsteps = audio.GetFootstepSystem();
        auto* ambience = audio.GetAmbienceMixer();
        const bool footstepsLoaded = ReloadDefinition(assets, footsteps, "footsteps", "Audio/Footsteps.json",
                                                       &AudioModule::FootstepReloadReport::EntryCount);
        const bool ambienceLoaded = ReloadDefinition(assets, ambience, "ambience", "Audio/Ambience/Default.ambience.json",
                                                       &AudioModule::AmbienceReloadReport::LayerCount);
        const bool eventsLoaded = ReloadDefinition(assets, audio.GetEventBinding(), "events", "Audio/Events.json",
                                                   &AudioModule::AudioEventReloadReport::EventCount);

        m_Inputs = Core::Container::MakeUnique<Inputs>(engine);
        if (footsteps)
        {
            footsteps->SetSurfaceQuery(&m_Inputs->Query);
            m_Inputs->Footsteps = footsteps;
        }
        if (ambience)
        {
            ambience->SetEnvironmentSource(&m_Inputs->Source);
            m_Inputs->Ambience = ambience;
        }
        return footstepsLoaded && ambienceLoaded && eventsLoaded;
    }

    void GameAudioInputs::Uninstall()
    {
        if (!m_Inputs)
        {
            return;
        }

        if (auto* audio = AudioModule::FindAudioModule(Core::Module::GetModuleRegistry()))
        {
            if (auto* footsteps = audio->GetFootstepSystem(); footsteps && footsteps == m_Inputs->Footsteps)
            {
                footsteps->SetSurfaceQuery(nullptr);
            }
            if (auto* ambience = audio->GetAmbienceMixer(); ambience && ambience == m_Inputs->Ambience)
            {
                ambience->SetEnvironmentSource(nullptr);
            }
        }
        m_Inputs.reset();
    }

    void GameAudioInputs::Tick()
    {
        if (m_Inputs)
        {
            m_Inputs->Source.UpdateGameTime();
        }
    }

    QuadrupedFootstepComponent* GameAudioInputs::AttachQuadruped(Core::World& world, Core::Entity& animatorEntity)
    {
        if (!m_Inputs || &world != &m_Inputs->World || animatorEntity.GetWorld() != &world ||
            !animatorEntity.GetComponent<Core::Component::AnimatorComponent>())
        {
            return nullptr;
        }

        auto* component = animatorEntity.GetComponent<QuadrupedFootstepComponent>();
        if (!component)
        {
            component = world.CreateComponent<QuadrupedFootstepComponent>(&animatorEntity);
        }
        if (component)
        {
            m_Inputs->Source.SetGrassProbe(animatorEntity.GetEntityHandle());
        }
        return component;
    }
} // 名前空間 Game::Gameplay::Audio
