#pragma once

#include "Audio/AmbienceMixer.h"
#include "Audio/AudioEventBinding.h"
#include "Audio/AudioMixer.h"
#include "Audio/AudioNoiseEvents.h"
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
        /// 遮蔽の照会から除く物体とコライダーを指定する実装を登録する。GameThread 専用。
        /// 呼び手が登録中の寿命を保証し、nullptr で登録を外す。
        virtual void SetListenerQueryFilterSource(const IAudioListenerQueryFilterSource* source) = 0;
        /** @brief 足音の仕組みを返す。持たないモジュールは nullptr。 */
        [[nodiscard]] virtual IFootstepSystem* GetFootstepSystem() { return nullptr; }
        /** @brief 環境音のミキサーを返す。持たないモジュールは nullptr。 */
        [[nodiscard]] virtual IAmbienceMixer* GetAmbienceMixer() { return nullptr; }
        /** @brief 名前付きの音のイベントの対応表を返す。持たないモジュールは nullptr。GameThread 専用。 */
        [[nodiscard]] virtual IAudioEventBinding* GetEventBinding() { return nullptr; }
        /** @brief 音の出来事の列を読み取り専用で返す。持たないモジュールは nullptr。読み手は CreateCursor でカーソルを作り、Read で各出来事を 1 回だけ読む。GameThread 専用。 */
        [[nodiscard]] virtual const AudioNoiseQueue* GetNoiseQueue() const { return nullptr; }
        /** @brief 直近の Tick で解決したリスナーの姿勢を返す。Tick の前・リスナーを解決できず原点へ退避している間・持たないモジュールは false。GameThread 専用。 */
        [[nodiscard]] virtual bool TryGetResolvedListener(AudioListenerState& outState) const { (void)outState; return false; }
    };

    [[nodiscard]] Core::Container::TUniquePtr<IAudioModule> CreateAudioModule(const AudioModuleOptions& options = {});
    IAudioModule* RegisterAudioModule(Core::Module::ModuleRegistry& registry, const AudioModuleOptions& options = {});
    IAudioModule* FindAudioModule(Core::Module::ModuleRegistry& registry);
} // namespace NorvesLib::Modules::Audio
