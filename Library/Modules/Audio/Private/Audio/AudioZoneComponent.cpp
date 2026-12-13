// 音のゾーンのコンポーネントの登録と既定値を実装する。
#include "Audio/AudioZoneComponent.h"

#include "Audio/AmbienceMixer.h"
#include "Audio/AudioZoneResolver.h"

namespace NorvesLib::Modules::Audio
{
    IMPLEMENT_CLASS(AudioZoneComponent, Core::Component::Component)

    AudioZoneComponent::AudioZoneComponent()
    {
        Shape = AudioZoneShape::Box;
        BoxHalfExtents = Math::Vector3(5.0f, 2.5f, 5.0f);
        SphereRadius = 5.0f;
        Indoor = 1.0f;
        ReverbOverride = AudioZoneReverbOverride::None;
        Priority = 0;
        TimeConstantSeconds = kAudioZoneDefaultTimeConstantSeconds;
    }

    void AudioZoneComponent::Initialize()
    {
        if (HasFlag(Core::OF_Initialized))
        {
            return;
        }
        Super::Initialize();
        m_AudioModule = FindAudioModule(Core::Module::GetModuleRegistry());
        if (auto* host = Private::FindAudioZoneHost(m_AudioModule))
        {
            host->RegisterZone(*this);
        }
    }

    IAudioModule* AudioZoneComponent::FindRegisteredModule() const
    {
        IAudioModule* module = FindAudioModule(Core::Module::GetModuleRegistry());
        return module == m_AudioModule ? module : nullptr;
    }

    void AudioZoneComponent::Finalize()
    {
        if (auto* host = Private::FindAudioZoneHost(FindRegisteredModule()))
        {
            host->UnregisterZone(*this);
        }
        m_AudioModule = nullptr;
        Super::Finalize();
    }
}
