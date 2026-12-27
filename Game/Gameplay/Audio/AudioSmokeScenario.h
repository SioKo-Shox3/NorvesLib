// 音声の動作確認で使う起動引数と、各モードの開始・更新・停止の手順を定義する。
#pragma once

#include "Debug/DebugConfig.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Modules::Audio
{
    class IAudioModule;
    struct AudioListenerState;
}

namespace Game::Gameplay::Audio
{
    enum class EAudioSmokeMode : uint8_t
    {
        Basic,
        Spatial,
        Stream,
        Ambience
    };

    struct AudioSmokeOptions
    {
        bool bRequested = false;
        EAudioSmokeMode Mode = EAudioSmokeMode::Basic;
        double Minutes = 10.0;
        double HitchAtSeconds = 300.0; // 時刻を省いた場合は、引数を読み終えてから再生時間の半分に設定する。
        uint32_t HitchMs = 300;
        double RainSeconds = 40.0;
    };

    bool ParseAudioSmokeArguments(
        const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& args,
        AudioSmokeOptions& outOptions, NorvesLib::Core::Container::String& outError);

    // 再生前に毎フレーム Update を呼び、true になったら outListener の位置と向きで始める。
    // 2 秒待ってもカメラがなければ原点を返し、HasCamera は false になる。
    class AudioSmokeListenerWait
    {
    public:
        bool Update(NorvesLib::Modules::Audio::IAudioModule& audio, int64_t nowNs,
                    NorvesLib::Modules::Audio::AudioListenerState& outListener);
        bool HasCamera() const
        {
            return m_bHasCamera;
        }

    private:
        int64_t m_WaitStartNs = -1;
        bool m_bHasCamera = false;
    };

    enum class EAudioSmokeProgress : uint8_t
    {
        Running,
        Finished,
        Failed
    };

    class IAudioSmokeScenario
    {
    public:
        virtual ~IAudioSmokeScenario() = default;

        // バンクの読み込み直後に一度だけ呼ぶ。失敗時は outFailure にログ用の理由を返す。
        virtual bool Start(NorvesLib::Modules::Audio::IAudioModule& audio,
                           const NorvesLib::Core::Asset::AssetSystem& assets, const char*& outFailure) = 0;
        virtual EAudioSmokeProgress Update(NorvesLib::Modules::Audio::IAudioModule& audio,
                                           int64_t nowNs, const char*& outFailure) = 0;
        // 再生を止め、登録した入力を外して設定を戻す。開始の失敗後や停止後にも呼べる。
        virtual void Stop(NorvesLib::Modules::Audio::IAudioModule& audio) = 0;
    };

    using AudioSmokeScenarioPtr = NorvesLib::Core::Container::TUniquePtr<IAudioSmokeScenario>;

    AudioSmokeScenarioPtr CreateAudioSmokeScenario(const AudioSmokeOptions& options);
    AudioSmokeScenarioPtr CreateAudioSmokeSpatial(const AudioSmokeOptions& options);
    AudioSmokeScenarioPtr CreateAudioSmokeStream(const AudioSmokeOptions& options);
    AudioSmokeScenarioPtr CreateAudioSmokeAmbience(const AudioSmokeOptions& options);
}
#endif
