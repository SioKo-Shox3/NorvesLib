#include "Audio/AudioDomain.h"
#include "Audio/AudioComponent.h"

#include "Audio/AmbienceMixerImpl.h"
#include "Audio/AudioEventBindingImpl.h"
#include "Audio/AudioListenerComponent.h"
#include "Audio/AudioListenerResolver.h"
#include "Audio/AudioMixerDomain.h"
#include "Audio/AudioOcclusionUpdater.h"
#include "Audio/AudioScriptBindings.h"
#include "Audio/AudioSpatialHost.h"
#include "Audio/AudioZoneComponent.h"
#include "Audio/AudioZoneResolver.h"
#include "Audio/FootstepSystemImpl.h"
#include "Audio/NullAudioBackend.h"
#include "Audio/SoundSystem.h"
#include "CoreTypes.h"
#include "Engine/Engine.h"
#include "Engine/SimulationPauseState.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Thread/Thread.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::Audio
{
    namespace
    {
        constexpr const char* kAudioModuleName = "NorvesAudioModule";

        const char* GetFailureReason(AudioResult result)
        {
            switch (result)
            {
            case AudioResult::Success:
                return "success";
            case AudioResult::AlreadyInState:
                return "already_in_state";
            case AudioResult::InvalidState:
                return "invalid_state";
            case AudioResult::StaleHandle:
                return "stale_handle";
            case AudioResult::BackendFailure:
                return "backend_failure";
            case AudioResult::Rejected:
                return "rejected";
            }
            return "unknown_audio_result";
        }
    } // namespace

    IAudioModule* FindAudioModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IAudioModule*>(registry.FindModule(Core::Identity(kAudioModuleName)));
    }
} // namespace NorvesLib::Modules::Audio

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        template <typename T>
        void RegisterComponent(Core::Container::VariableArray<T*>& components, T& component)
        {
            if (std::find(components.begin(), components.end(), &component) == components.end())
            {
                components.push_back(&component);
            }
        }

        template <typename T>
        void UnregisterComponent(Core::Container::VariableArray<T*>& components, T& component)
        {
            const auto it = std::find(components.begin(), components.end(), &component);
            if (it != components.end())
            {
                components.erase(it);
            }
        }

        SoundPauseScope GetPauseScope(uint32_t reasons)
        {
            using Core::Engine::EPauseReason;
            constexpr uint32_t allReasons = PauseReasonBit(EPauseReason::FocusLost) | PauseReasonBit(EPauseReason::Minimized);
            if ((reasons & allReasons) != 0)
            {
                return SoundPauseScope::All;
            }
            return reasons != 0 ? SoundPauseScope::World : SoundPauseScope::None;
        }

        class AudioServiceModule final : public IAudioModule, public IAudioSpatialHost, public IAudioZoneHost
        {
        public:
            explicit AudioServiceModule(Core::Container::TUniquePtr<IAudioService> service,
                                        const AudioModuleOptions& options, bool bBackendCreateFailed)
                : m_Service(std::move(service)), m_Mixer(Core::Container::MakeUnique<AudioMixerDomain>()), m_Options(options)
            {
                m_FootstepSystem = Core::Container::MakeUnique<FootstepSystemImpl>(Random::Generator{});
                m_AmbienceMixer = Core::Container::MakeUnique<AmbienceMixerImpl>(kAmbiencePhaseSeed);
                m_AmbienceMixer->SetReverbTarget(m_Mixer.get());
                m_EventBinding = Core::Container::MakeUnique<AudioEventBindingImpl>();
                if (bBackendCreateFailed)
                {
                    SetFallbackStatus("backend_create_failed");
                }
                m_Mixer->BindService(m_Service.get());
                if (m_Service)
                {
                    m_SoundSystem = Core::Container::MakeUnique<SoundSystem>(*m_Service, Random::Generator{});
                    SetAudioServiceSpatialVoiceSource(*m_Service, m_SoundSystem.get());
                    m_SoundSystem->BindMixer(m_Mixer.get());
                    m_FootstepSystem->SetSoundSystem(m_SoundSystem.get());
                    m_AmbienceMixer->SetSoundSystem(m_SoundSystem.get());
                    m_EventBinding->SetSoundSystem(m_SoundSystem.get());
                    m_SoundSystem->SetAudioOcclusion(GetAudioServiceOcclusion(*m_Service));
                    m_SoundSystem->SetNoiseQueue(&m_NoiseQueue);
                }
            }

            Core::Identity GetModuleId() const override
            {
                return Core::Identity(kAudioModuleName);
            }

            const char* GetName() const override
            {
                return kAudioModuleName;
            }

            bool Install(Core::Engine::Engine& engine) override
            {
                if (!m_Service)
                {
                    return false;
                }
                m_Engine = &engine;
                SetAudioServiceAcousticsEvaluator(*m_Service, &engine.GetAcoustics());
                m_CameraListenerSource.SetEngine(&engine);
                return true;
            }

            void RegisterReflectedTypes() override
            {
                Core::ClassRegistry::Get().RegisterClass(AudioComponent::StaticClass());
                Core::ClassRegistry::Get().RegisterClass(AudioListenerComponent::StaticClass());
                Core::ClassRegistry::Get().RegisterClass(AudioZoneComponent::StaticClass());
            }

            void RegisterScriptBindings(Core::IScriptBindingRegistry& registry) override
            {
                m_ScriptBindingState.SoundSystem = m_bShutdown ? nullptr : m_SoundSystem.get();
                Private::RegisterAudioScriptBindings(registry, m_ScriptBindingState);
            }

            bool Initialize() override
            {
                if (!m_Service || m_bInitialized || m_bShutdown)
                {
                    return false;
                }
                bool bServiceInitialized = false;
                AudioResult result = InitializeServiceAndBuses(bServiceInitialized);
                if (result != AudioResult::Success && m_Options.bAllowNullBackendFallback &&
                    m_BackendStatus.Kind != AudioBackendKind::Null)
                {
                    const char* reason = bServiceInitialized ? "bus_setup_failed" : GetFailureReason(result);
                    // SoundSystem の参照先を破棄する前に、参照する側を終了して外す。
                    m_FootstepSystem->SetSoundSystem(nullptr);
                    m_AmbienceMixer->SetSoundSystem(nullptr);
                    m_EventBinding->SetSoundSystem(nullptr);
                    m_SoundSystem->Shutdown();
                    SetAudioServiceSpatialVoiceSource(*m_Service, nullptr);
                    m_SoundSystem.reset();
                    m_Mixer->BindService(nullptr);
                    m_Service->Shutdown();
                    m_Service = CreateAudioServiceForBackend(Core::Container::MakeUnique<NullAudioBackend>());
                    m_LastBackendResetCount = 0;
                    if (m_Engine)
                    {
                        SetAudioServiceAcousticsEvaluator(*m_Service, &m_Engine->GetAcoustics());
                    }
                    m_SoundSystem = Core::Container::MakeUnique<SoundSystem>(*m_Service, Random::Generator{});
                    SetAudioServiceSpatialVoiceSource(*m_Service, m_SoundSystem.get());
                    m_SoundSystem->BindMixer(m_Mixer.get());
                    m_FootstepSystem->SetSoundSystem(m_SoundSystem.get());
                    m_AmbienceMixer->SetSoundSystem(m_SoundSystem.get());
                    m_EventBinding->SetSoundSystem(m_SoundSystem.get());
                    m_SoundSystem->SetAudioOcclusion(GetAudioServiceOcclusion(*m_Service));
                    m_SoundSystem->SetNoiseQueue(&m_NoiseQueue);
                    result = InitializeServiceAndBuses(bServiceInitialized);
                    if (result == AudioResult::Success)
                    {
                        SetFallbackStatus(reason);
                    }
                }
                if (result != AudioResult::Success)
                {
                    if (bServiceInitialized)
                    {
                        m_Mixer->BindService(nullptr);
                        m_Service->Shutdown();
                    }
                    return false;
                }
                m_bInitialized = true;
                if (m_Engine)
                {
                    OnPauseStateChanged(m_Engine->GetSimulationPauseState().GetActiveReasons());
                }
                if (m_BackendStatus.bFellBackToNull)
                {
                    LOG_WARNING("AUDIO_BACKEND fallback=null reason=%s", m_FallbackReason);
                }
                return true;
            }

            void OnPauseStateChanged(uint32_t reasons) override
            {
                if (!m_Service || !m_SoundSystem || !m_bInitialized || m_bShutdown)
                {
                    return;
                }
                const SoundPauseScope scope = GetPauseScope(reasons);
                SetAudioServiceSuspended(*m_Service, scope == SoundPauseScope::All);
                m_SoundSystem->SetPauseScope(scope);
                if (scope != GetPauseScope(m_LastPauseReasons))
                {
                    LOG_INFO("AUDIO_PAUSE scope=%s reasons=0x%x 音の一時停止範囲を更新しました。",
                             scope == SoundPauseScope::All ? "all" : scope == SoundPauseScope::World ? "world" : "none", reasons);
                }
                m_LastPauseReasons = reasons;
            }

            void Tick(float deltaSeconds) override
            {
                m_NoiseQueue.Advance(deltaSeconds);
                if (m_Service && !m_bShutdown)
                {
                    // サービスが Tick 内で遮蔽を評価する前に、今回の位置と除外条件をそろえる。
                    auto* occlusion = GetAudioServiceOcclusion(*m_Service);
                    ResolveListener(deltaSeconds, occlusion);
                    m_Service->Tick();
                    if (occlusion)
                    {
                        // 次の Tick までに登録が外れても、今回の除外条件を使い回さない。
                        occlusion->ClearResolvedListenerPosition();
                    }
                    if (m_bInitialized && !m_bShutdown && m_SoundSystem)
                    {
                        const uint64_t resetCount = GetAudioServiceBackendResetCount(*m_Service);
                        if (resetCount != m_LastBackendResetCount)
                        {
                            m_LastBackendResetCount = resetCount;
                            if (IsAudioServiceBackendReady(*m_Service))
                            {
                                const AudioResult mixerResult = m_Mixer->ReapplyBackendState();
                                if (mixerResult != AudioResult::Success)
                                {
                                    // 欠けたバスの声は Master へ回り、ミュートした音も鳴るので、音なしで次の装置の通知を待つ。
                                    LOG_WARNING("AUDIO_DEVICE mixer_reapply=failed result=%d バスと音量を作り直しの後に戻せませんでした。",
                                                static_cast<int>(mixerResult));
                                    EnterAudioServiceSilentMode(*m_Service);
                                }
                            }
                            m_SoundSystem->OnBackendDeviceLost();
                        }
                    }
                    const auto& listener = m_ResolvedListener;
                    m_SoundSystem->SetListener(listener);
                    for (AudioComponent* emitter : m_SpatialEmitters)
                    {
                        emitter->SyncSpatialEmitter(*m_SoundSystem);
                    }

                    AmbienceZoneOverride zone;
                    if (m_bHasResolvedListener)
                    {
                        const auto* selected = SelectAudioZone(
                            Core::Container::Span<AudioZoneComponent* const>(m_Zones), listener.Position);
                        if (selected)
                        {
                            zone.bActive = true;
                            zone.Indoor = *selected->getIndoor();
                            zone.TimeConstantSeconds = *selected->getTimeConstantSeconds();
                            switch (*selected->getReverbOverride())
                            {
                            case AudioZoneReverbOverride::None:
                                break;
                            case AudioZoneReverbOverride::Outdoor:
                                zone.ReverbPreset = AudioReverbPresetId::Outdoor;
                                zone.bHasReverbPreset = true;
                                break;
                            case AudioZoneReverbOverride::Forest:
                                zone.ReverbPreset = AudioReverbPresetId::Forest;
                                zone.bHasReverbPreset = true;
                                break;
                            case AudioZoneReverbOverride::Indoor:
                                zone.ReverbPreset = AudioReverbPresetId::Indoor;
                                zone.bHasReverbPreset = true;
                                break;
                            }
                        }
                    }
                    m_AmbienceMixer->SetListenerPosition(listener.Position);
                    m_AmbienceMixer->SetZoneOverride(zone);
                    m_FootstepSystem->Update(deltaSeconds);
                    m_EventBinding->Update(deltaSeconds);
                    m_AmbienceMixer->Update(deltaSeconds);
                    m_SoundSystem->Update(deltaSeconds);
                }
            }

            void Shutdown() override
            {
                m_bShutdown = true;
                m_ScriptBindingState.SoundSystem = nullptr;
                m_NoiseQueue.Clear();
                m_Listeners.clear();
                m_Zones.clear();
                m_SpatialEmitters.clear();
                m_ListenerResolver.Reset();
                m_ListenerQueryFilterSource = nullptr;
                m_bHasResolvedListener = false;
                m_FootstepSystem->Shutdown();
                m_AmbienceMixer->Shutdown();
                m_EventBinding->Shutdown();
                if (m_Service)
                {
                    m_SoundSystem->Shutdown();
                    SetAudioServiceSpatialVoiceSource(*m_Service, nullptr);
                    m_SoundSystem->SetAudioOcclusion(nullptr);
                    m_Mixer->Shutdown();
                    m_Service->Shutdown();
                }
            }

            void Uninstall(Core::Engine::Engine& engine) override
            {
                if (m_Engine == &engine)
                {
                    if (m_Service)
                    {
                        SetAudioServiceAcousticsEvaluator(*m_Service, nullptr);
                    }
                    m_Engine = nullptr;
                    m_CameraListenerSource.SetEngine(nullptr);
                    m_ListenerResolver.Reset();
                    m_ListenerQueryFilterSource = nullptr;
                    m_bHasResolvedListener = false;
                }
            }

            void RegisterListener(AudioListenerComponent& listener) override
            {
                RegisterComponent(m_Listeners, listener);
            }

            void UnregisterListener(AudioListenerComponent& listener) override
            {
                UnregisterComponent(m_Listeners, listener);
            }

            void RegisterZone(AudioZoneComponent& zone) override
            {
                RegisterComponent(m_Zones, zone);
            }

            void UnregisterZone(AudioZoneComponent& zone) override
            {
                UnregisterComponent(m_Zones, zone);
            }

            void RegisterSpatialEmitter(AudioComponent& emitter) override
            {
                RegisterComponent(m_SpatialEmitters, emitter);
            }

            void UnregisterSpatialEmitter(AudioComponent& emitter) override
            {
                UnregisterComponent(m_SpatialEmitters, emitter);
            }

            IAudioService& GetAudioService() override
            {
                return *m_Service;
            }

            ISoundSystem& GetSoundSystem() override
            {
                return *m_SoundSystem;
            }

            IAudioMixer& GetMixer() override
            {
                return *m_Mixer;
            }

            IAudioOcclusion* GetAudioOcclusion() override
            {
                return m_Service ? GetAudioServiceOcclusion(*m_Service) : nullptr;
            }

            void SetListenerQueryFilterSource(const IAudioListenerQueryFilterSource* source) override
            {
                if (Thread::Thread::GetCurrentThreadId() == m_OwnerThreadId && !m_bShutdown)
                {
                    m_ListenerQueryFilterSource = source;
                }
            }

            IFootstepSystem* GetFootstepSystem() override
            {
                return m_FootstepSystem.get();
            }

            IAmbienceMixer* GetAmbienceMixer() override
            {
                return m_AmbienceMixer.get();
            }

            IAudioEventBinding* GetEventBinding() override
            {
                return m_EventBinding.get();
            }

            const AudioNoiseQueue* GetNoiseQueue() const override
            {
                return &m_NoiseQueue;
            }

            const AudioBackendStatus& GetBackendStatus() const override
            {
                return m_BackendStatus;
            }

            [[nodiscard]] bool TryGetResolvedListener(AudioListenerState& outState) const override
            {
                if (!m_bHasResolvedListener)
                {
                    return false;
                }
                outState = m_ResolvedListener;
                return true;
            }

        private:
            void ResolveListener(float deltaSeconds, AudioOcclusionUpdater* occlusion)
            {
                m_ResolvedListener = m_ListenerResolver.Resolve(m_CameraListenerSource,
                    Core::Container::Span<AudioListenerComponent* const>(m_Listeners), deltaSeconds);
                m_bHasResolvedListener = !m_ListenerResolver.IsUsingFallback();
                const auto* entity = m_ListenerResolver.GetResolvedEntity();
                m_ListenerResolver.ClearResolvedEntity();
                if (!occlusion)
                {
                    return;
                }
                if (!m_bHasResolvedListener)
                {
                    occlusion->ClearResolvedListenerPosition();
                    return;
                }

                Core::Scene::PhysicsQueryFilter filter{};
                if (entity)
                {
                    filter.IgnoreEntity = entity->GetEntityHandle();
                    if (m_ListenerQueryFilterSource)
                    {
                        m_ListenerQueryFilterSource->FillListenerQueryFilter(*entity, filter);
                    }
                }
                occlusion->SetResolvedListenerPosition(m_ResolvedListener.Position, filter);
            }

            AudioResult InitializeServiceAndBuses(bool& bServiceInitialized)
            {
                AudioResult result = m_Service->Initialize();
                bServiceInitialized = result == AudioResult::Success;
                if (!bServiceInitialized)
                {
                    return result;
                }
                m_Mixer->BindService(m_Service.get());
                result = m_Mixer->ReapplyBackendState();
                if (result != AudioResult::Success)
                {
                    LOG_WARNING("AUDIO_MIXER bus_setup=failed result=%d", static_cast<int>(result));
                }
                return result;
            }

            void SetFallbackStatus(const char* reason)
            {
                m_BackendStatus.Kind = AudioBackendKind::Null;
                m_BackendStatus.bFellBackToNull = true;
                m_BackendStatus.Reason = reason;
                m_FallbackReason = reason;
            }

            Core::Container::TUniquePtr<IAudioService> m_Service;
            Core::Container::TUniquePtr<AudioMixerDomain> m_Mixer;
            AudioNoiseQueue m_NoiseQueue;
            Core::Container::TUniquePtr<SoundSystem> m_SoundSystem;
            Private::AudioScriptBindingState m_ScriptBindingState;
            Core::Container::TUniquePtr<FootstepSystemImpl> m_FootstepSystem;
            Core::Container::TUniquePtr<AmbienceMixerImpl> m_AmbienceMixer;
            Core::Container::TUniquePtr<AudioEventBindingImpl> m_EventBinding;
            Core::Engine::Engine* m_Engine = nullptr;
            MainCameraAudioListenerSource m_CameraListenerSource;
            AudioListenerResolver m_ListenerResolver;
            const Thread::Thread::ThreadId m_OwnerThreadId = Thread::Thread::GetCurrentThreadId();
            const IAudioListenerQueryFilterSource* m_ListenerQueryFilterSource = nullptr;
            Core::Container::VariableArray<AudioListenerComponent*> m_Listeners;
            Core::Container::VariableArray<AudioZoneComponent*> m_Zones;
            Core::Container::VariableArray<AudioComponent*> m_SpatialEmitters;
            AudioModuleOptions m_Options;
            AudioBackendStatus m_BackendStatus;
            const char* m_FallbackReason = "";
            uint64_t m_LastBackendResetCount = 0;
            uint32_t m_LastPauseReasons = 0;
            bool m_bInitialized = false;
            bool m_bShutdown = false;
            AudioListenerState m_ResolvedListener{};
            bool m_bHasResolvedListener = false;
        };
    } // namespace

    Core::Container::TUniquePtr<IAudioModule> CreateAudioModuleForBackend(
        Core::Container::TUniquePtr<IAudioBackend> backend, const AudioModuleOptions& options)
    {
        const bool bBackendCreateFailed = backend == nullptr;
        if (bBackendCreateFailed && options.bAllowNullBackendFallback)
        {
            backend = Core::Container::MakeUnique<NullAudioBackend>();
        }
        auto service = CreateAudioServiceForBackend(std::move(backend));
        if (!service)
        {
            return {};
        }
        return Core::Container::MakeUnique<AudioServiceModule>(std::move(service), options, bBackendCreateFailed);
    }
} // namespace NorvesLib::Modules::Audio::Private
