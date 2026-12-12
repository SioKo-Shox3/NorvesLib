// 名前付きの音のイベントの再生と、対応する定義の切り替えを管理する。
#pragma once

#include "Audio/AudioEventDefinition.h"
#include "Container/UnorderedSet.h"

namespace NorvesLib::Modules::Audio::Private
{
    class SoundSystem;

    /** 名前付きの音のイベントの実装。モジュールが持ち、SoundSystem を借りる。GameThread 専用。 */
    class AudioEventBindingImpl final : public IAudioEventBinding, private IAudioEventSoundLookup
    {
    public:
        void SetSoundSystem(SoundSystem* soundSystem);
        void Update(float deltaSeconds);
        void Shutdown();

        AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, AudioEventReloadReport& outReport) override;
        AudioResult Post(Core::Identity eventName, const Math::Vector3& position, uint64_t ownerKey) override;
        [[nodiscard]] bool HasActiveDefinition() const override;
        [[nodiscard]] AudioEventRuntimeDiagnostics GetDiagnostics() const override;

    private:
        [[nodiscard]] AudioEventSoundInfo FindSound(SoundId id) const override;

        SoundSystem* m_SoundSystem = nullptr;
        AudioEventDefinition m_Active;
        AudioEventDefinition m_Pending;
        bool m_bHasActive = false;
        bool m_bHasPending = false;
        Core::Container::UnorderedSet<uint64_t> m_WarnedNames;
        AudioEventRuntimeDiagnostics m_Diagnostics;
    };
} // namespace NorvesLib::Modules::Audio::Private
