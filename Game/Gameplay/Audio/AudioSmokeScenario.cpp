// 音声の動作確認の引数を検査し、選ばれたモードの処理を作る。
#include "AudioSmokeScenario.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
#include "Audio/IAudioModule.h"
#include "Container/StringView.h"
#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace Game::Gameplay::Audio
{
    using namespace NorvesLib::Core::Container;

    namespace
    {
        bool ParseSecondsOrMinutes(const String& text, double& outValue)
        {
            constexpr StringView decimalCharacters(TEXT("0123456789+-.eE"));
            AnsiString buffer;
            for (const TCHAR ch : text)
            {
                if (decimalCharacters.find(ch) == StringView::npos)
                {
                    return false;
                }
                buffer.push_back(static_cast<char>(ch));
            }
            const char* begin = buffer.c_str();
            char* end = nullptr;
            errno = 0;
            const double value = std::strtod(begin, &end);
            if (end == begin || *end != '\0' || !std::isfinite(value) || errno == ERANGE)
            {
                return false;
            }
            outValue = value;
            return true;
        }

        bool ParseHitchMs(const String& text, uint32_t& outValue)
        {
            uint32_t value = 0;
            for (const TCHAR ch : text)
            {
                if (ch < TEXT('0') || ch > TEXT('9'))
                {
                    return false;
                }
                value = value * 10 + static_cast<uint32_t>(ch - TEXT('0'));
                if (value > 10000)
                {
                    return false;
                }
            }
            outValue = value;
            return !text.empty();
        }
    }

    bool ParseAudioSmokeArguments(const VariableArray<String>& args, AudioSmokeOptions& outOptions, String& outError)
    {
        outError.clear();
        AudioSmokeOptions options;
        bool bMinutes = false;
        bool bHitchAt = false;
        bool bHitchMs = false;
        bool bRainSeconds = false;
        for (const auto& arg : args)
        {
            if (arg.find(TEXT("--audio-smoke")) != 0)
            {
                continue;
            }
            const auto separator = arg.find(TEXT('='));
            const String name = arg.substr(0, separator);
            const String value = separator == String::npos ? String{} : arg.substr(separator + 1);
            if (name == TEXT("--audio-smoke"))
            {
                if (options.bRequested)
                {
                    outError = TEXT("--audio-smoke が重複しています。モードの有無にかかわらず一度だけ指定してください");
                    return false;
                }
                options.bRequested = true;
                if (separator == String::npos)
                {
                    options.Mode = EAudioSmokeMode::Basic;
                }
                else if (value == TEXT("spatial"))
                {
                    options.Mode = EAudioSmokeMode::Spatial;
                }
                else if (value == TEXT("stream"))
                {
                    options.Mode = EAudioSmokeMode::Stream;
                }
                else if (value == TEXT("ambience"))
                {
                    options.Mode = EAudioSmokeMode::Ambience;
                }
                else
                {
                    outError = TEXT("--audio-smoke のモードには spatial、stream、ambience のいずれかを指定してください");
                    return false;
                }
            }
            else if (name == TEXT("--audio-smoke-minutes"))
            {
                if (bMinutes || !ParseSecondsOrMinutes(value, options.Minutes) ||
                    options.Minutes <= 0.0 || options.Minutes > 1440.0)
                {
                    outError = TEXT("--audio-smoke-minutes には再生時間を 0 分より長く 1440 分以下の範囲で一度だけ指定してください");
                    return false;
                }
                bMinutes = true;
            }
            else if (name == TEXT("--audio-smoke-hitch-at"))
            {
                if (bHitchAt || !ParseSecondsOrMinutes(value, options.HitchAtSeconds))
                {
                    outError = TEXT("--audio-smoke-hitch-at には開始からの秒数を一度だけ指定してください");
                    return false;
                }
                bHitchAt = true;
            }
            else if (name == TEXT("--audio-smoke-hitch-ms"))
            {
                if (bHitchMs || !ParseHitchMs(value, options.HitchMs))
                {
                    outError = TEXT("--audio-smoke-hitch-ms には 0〜10000 の整数を一度だけ指定してください");
                    return false;
                }
                bHitchMs = true;
            }
            else if (name == TEXT("--audio-smoke-rain-seconds"))
            {
                if (bRainSeconds || !ParseSecondsOrMinutes(value, options.RainSeconds) ||
                    options.RainSeconds < 5.0 || options.RainSeconds > 3600.0)
                {
                    outError = TEXT("--audio-smoke-rain-seconds には 5〜3600 の秒数を一度だけ指定してください");
                    return false;
                }
                bRainSeconds = true;
            }
            else if (name.find(TEXT("--audio-smoke-")) == 0)
            {
                outError = name;
                outError += TEXT(" は音声の動作確認で使える引数ではありません");
                return false;
            }
        }

        if ((bMinutes || bHitchAt || bHitchMs) && options.Mode != EAudioSmokeMode::Stream)
        {
            outError = TEXT("再生時間とヒッチの指定には --audio-smoke=stream が必要です");
            return false;
        }
        if (bRainSeconds && options.Mode != EAudioSmokeMode::Ambience)
        {
            outError = TEXT("--audio-smoke-rain-seconds には --audio-smoke=ambience が必要です");
            return false;
        }
        const double duration = options.Minutes * 60.0;
        if (!bHitchAt)
        {
            options.HitchAtSeconds = duration * 0.5;
        }
        else if (options.HitchAtSeconds < 0.0 || options.HitchAtSeconds >= duration)
        {
            outError = TEXT("--audio-smoke-hitch-at には 0 秒以上、再生時間未満の値を指定してください");
            return false;
        }
        outOptions = options;
        return true;
    }

    bool AudioSmokeListenerWait::Update(NorvesLib::Modules::Audio::IAudioModule& audio, int64_t nowNs,
                                        NorvesLib::Modules::Audio::AudioListenerState& outListener)
    {
        if (m_WaitStartNs < 0)
        {
            m_WaitStartNs = nowNs;
        }
        m_bHasCamera = audio.TryGetResolvedListener(outListener);
        if (m_bHasCamera)
        {
            return true;
        }
        outListener = {};
        return nowNs - m_WaitStartNs >= 2'000'000'000;
    }

    AudioSmokeScenarioPtr CreateAudioSmokeScenario(const AudioSmokeOptions& options)
    {
        switch (options.Mode)
        {
        case EAudioSmokeMode::Spatial:
            return CreateAudioSmokeSpatial(options);
        case EAudioSmokeMode::Stream:
            return CreateAudioSmokeStream(options);
        case EAudioSmokeMode::Ambience:
            return CreateAudioSmokeAmbience(options);
        case EAudioSmokeMode::Basic:
            return {};
        }
        return {};
    }
}
#endif
