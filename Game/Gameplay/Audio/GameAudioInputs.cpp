// 音の出来事を AI に渡し、四足に足音を取り付けた GameMode がある間だけ地表と環境の入力を登録する。
#include "GameAudioInputs.h"

#include "AmbienceEnvironmentSource.h"
#include "NoiseSinkBridge.h"
#include "TerrainSurfaceQuery.h"
#include "AI/IAIModule.h"
#include "Asset/AssetSystem.h"
#include "Audio/IAudioModule.h"
#include "Component/AnimatorComponent.h"
#include "Container/VariableArray.h"
#include "Core/Public/GameMode/GameModeScope.h"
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
        struct Binding
        {
            GameAudioInputs* Owner;
        };

        struct ScopeEntry
        {
            const Core::GameMode::GameModeScope* Scope;
            Core::EntityHandle GrassProbe;
        };

        Inputs(GameAudioInputs& owner, Core::Engine::Engine& engine, AmbienceWindClock& clock)
            : Source(engine, clock), Query(engine), CleanupBinding(Core::Container::MakeShared<Binding>(&owner)) {}

        bool RemoveScope(const Core::GameMode::GameModeScope* scope)
        {
            for (auto it = Scopes.begin(); it != Scopes.end(); ++it)
            {
                if (it->Scope == scope)
                {
                    Scopes.erase(it);
                    return true;
                }
            }
            return false;
        }

        AmbienceEnvironmentSource Source;
        TerrainSurfaceQuery Query;
        Core::Container::TSharedPtr<Binding> CleanupBinding;
        Core::Container::VariableArray<ScopeEntry> Scopes;

        // 解除時に同じ貸し出し先かを照合するためだけに記録する。
        AudioModule::IFootstepSystem* Footsteps = nullptr;
        AudioModule::IAmbienceMixer* Ambience = nullptr;
    };

    GameAudioInputs::GameAudioInputs() = default;

    GameAudioInputs::~GameAudioInputs()
    {
        Teardown();
    }

    bool GameAudioInputs::Install(AudioModule::IAudioModule& audio, Core::Engine::Engine& engine,
                                  const Core::Asset::AssetSystem& assets)
    {
        if (m_Engine && m_Engine != &engine)
        {
            Teardown();
        }

        auto* footsteps = audio.GetFootstepSystem();
        auto* ambience = audio.GetAmbienceMixer();
        const bool footstepsLoaded = ReloadDefinition(assets, footsteps, "footsteps", "Audio/Footsteps.json",
                                                       &AudioModule::FootstepReloadReport::EntryCount);
        const bool ambienceLoaded = ReloadDefinition(assets, ambience, "ambience", "Audio/Ambience/Default.ambience.json",
                                                       &AudioModule::AmbienceReloadReport::LayerCount);
        const bool eventsLoaded = ReloadDefinition(assets, audio.GetEventBinding(), "events", "Audio/Events.json",
                                                   &AudioModule::AudioEventReloadReport::EventCount);

        m_Engine = &engine;
        m_bUninstallPending = false;
        if (!m_Clock)
        {
            m_Clock = Core::Container::MakeUnique<AmbienceWindClock>(engine);
        }

        ReleaseAudioBindings();
        m_Audio = &audio;
        m_Audio->SetListenerQueryFilterSource(&m_ListenerFilter);
        const auto* queue = audio.GetNoiseQueue();
        auto* ai = NorvesLib::Modules::AI::FindAIModule(Core::Module::GetModuleRegistry());
        if (queue && ai)
        {
            m_NoiseBridge = Core::Container::MakeUnique<NoiseSinkBridge>(*queue, ai->GetPerception(), engine);
        }
        return footstepsLoaded && ambienceLoaded && eventsLoaded;
    }

    void GameAudioInputs::Uninstall()
    {
        if (m_Inputs && !m_Inputs->Scopes.empty())
        {
            ReleaseAudioBindings();
            m_bUninstallPending = true;
            return;
        }
        Teardown();
    }

    void GameAudioInputs::SetCanopyDensitySettings(const Core::Rendering::CanopyDensitySettings& settings)
    {
        m_CanopySettings = settings;
        if (m_Inputs)
        {
            m_Inputs->Source.SetCanopyDensitySettings(m_CanopySettings);
        }
    }

    void GameAudioInputs::ReleaseAudioBindings()
    {
        m_NoiseBridge.reset();
        if (m_Audio)
        {
            m_Audio->SetListenerQueryFilterSource(nullptr);
            m_Audio = nullptr;
        }
    }

    void GameAudioInputs::Teardown()
    {
        ReleaseAudioBindings();
        ReleaseInputs();
        m_Clock.reset();
        m_Engine = nullptr;
        m_bUninstallPending = false;
    }

    void GameAudioInputs::Tick()
    {
        if (m_Clock)
        {
            m_Clock->Update();
        }
        if (m_NoiseBridge)
        {
            // OnLateUpdate の後、音声モジュールの Tick が列の時刻を Advance で進める。
            // ここで渡した音を AI の知覚が読むのは次の固定ステップ。
            m_NoiseBridge->Tick();
        }
    }

    QuadrupedFootstepComponent* GameAudioInputs::AttachQuadruped(Core::World& world, Core::GameMode::GameModeScope& scope,
                                                               Core::Entity& animatorEntity)
    {
        if (m_bUninstallPending || !m_Engine || !m_Clock || &world != &m_Engine->GetWorld() ||
            animatorEntity.GetWorld() != &world || !animatorEntity.GetComponent<Core::Component::AnimatorComponent>())
        {
            return nullptr;
        }

        auto* component = animatorEntity.GetComponent<QuadrupedFootstepComponent>();
        if (!component)
        {
            component = world.CreateComponent<QuadrupedFootstepComponent>(&animatorEntity);
            if (!component)
            {
                return nullptr;
            }
        }

        if (!m_Inputs)
        {
            CreateInputs();
        }

        // 同じ scope での再取り付けは記録だけを末尾へ移し、後始末は初回のものを使う。
        if (!m_Inputs->RemoveScope(&scope))
        {
            scope.AddCleanup(Core::GameMode::GameModeCleanupPhase::BeforeEntities,
                [binding = m_Inputs->CleanupBinding, scopePtr = &scope]
                {
                    if (binding->Owner)
                    {
                        binding->Owner->DetachScope(scopePtr);
                    }
                });
        }
        const auto probe = animatorEntity.GetEntityHandle();
        m_Inputs->Scopes.push_back({&scope, probe});
        m_Inputs->Source.SetGrassProbe(probe);
        return component;
    }

    void GameAudioInputs::CreateInputs()
    {
        m_Inputs = Core::Container::MakeUnique<Inputs>(*this, *m_Engine, *m_Clock);
        m_Inputs->Source.SetCanopyDensitySettings(m_CanopySettings);
        if (auto* audio = AudioModule::FindAudioModule(Core::Module::GetModuleRegistry()))
        {
            if (auto* footsteps = audio->GetFootstepSystem())
            {
                footsteps->SetSurfaceQuery(&m_Inputs->Query);
                footsteps->SetSurfaceFallback(&m_Inputs->Query);
                m_Inputs->Footsteps = footsteps;
            }
            if (auto* ambience = audio->GetAmbienceMixer())
            {
                ambience->SetEnvironmentSource(&m_Inputs->Source);
                m_Inputs->Ambience = ambience;
            }
        }
    }

    void GameAudioInputs::DetachScope(const Core::GameMode::GameModeScope* scope)
    {
        if (!m_Inputs || !m_Inputs->RemoveScope(scope))
        {
            return;
        }
        if (m_Inputs->Scopes.empty())
        {
            if (m_bUninstallPending)
            {
                Teardown();
            }
            else
            {
                ReleaseInputs();
            }
            return;
        }
        m_Inputs->Source.SetGrassProbe(m_Inputs->Scopes.back().GrassProbe);
    }

    void GameAudioInputs::ReleaseInputs()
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
                footsteps->SetSurfaceFallback(nullptr);
            }
            if (auto* ambience = audio->GetAmbienceMixer(); ambience && ambience == m_Inputs->Ambience)
            {
                ambience->SetEnvironmentSource(nullptr);
            }
        }
        // 入力を破棄した後に残る後始末が、作り直した入力や破棄済みの持ち主に触れないようにする。
        m_Inputs->CleanupBinding->Owner = nullptr;
        m_Inputs.reset();
    }
} // 名前空間 Game::Gameplay::Audio
