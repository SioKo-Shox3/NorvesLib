#pragma once

#include "Audio/AmbienceMixer.h"
#include "Audio/AudioMixer.h"
#include "Audio/FootstepSystem.h"
#include "Audio/IAudioOcclusion.h"
#include "Audio/IAudioService.h"
#include "Audio/ISoundSystem.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::Audio
{
    struct AudioModuleOptions
    {
        bool bAllowNullBackendFallback = false;
    };

    enum class AudioBackendKind : uint8_t
    {
        Platform,
        Null,
    };

    struct AudioBackendStatus
    {
        AudioBackendKind Kind = AudioBackendKind::Platform;
        bool bFellBackToNull = false;
        Core::Container::String Reason;
    };

    /**
     * @brief 音声サービスと論理サウンド層を ModuleRegistry の寿命に結び付ける。
     */
    class IAudioModule : public Core::Module::IModule
    {
    public:
        virtual ~IAudioModule() = default;
        [[nodiscard]] virtual IAudioService& GetAudioService() = 0;
        [[nodiscard]] virtual ISoundSystem& GetSoundSystem() = 0;
        /** モジュールが所有するミキサーを返す。 */
        [[nodiscard]] virtual IAudioMixer& GetMixer() = 0;
        [[nodiscard]] virtual const AudioBackendStatus& GetBackendStatus() const = 0;
        /** @brief 声ごとの遮蔽の更新器を返す。持たないモジュールは nullptr。 */
        [[nodiscard]] virtual IAudioOcclusion* GetAudioOcclusion() { return nullptr; }
        /** @brief 足音の仕組みを返す。持たないモジュールは nullptr。 */
        [[nodiscard]] virtual IFootstepSystem* GetFootstepSystem() { return nullptr; }
        /** @brief 環境音のミキサーを返す。持たないモジュールは nullptr。 */
        [[nodiscard]] virtual IAmbienceMixer* GetAmbienceMixer() { return nullptr; }
    };

    [[nodiscard]] Core::Container::TUniquePtr<IAudioModule> CreateAudioModule(const AudioModuleOptions& options = {});
    IAudioModule* RegisterAudioModule(Core::Module::ModuleRegistry& registry, const AudioModuleOptions& options = {});
    IAudioModule* FindAudioModule(Core::Module::ModuleRegistry& registry);
} // namespace NorvesLib::Modules::Audio
