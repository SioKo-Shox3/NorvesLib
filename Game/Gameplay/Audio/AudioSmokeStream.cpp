// ストリーム再生の動作確認を選んだときに呼ぶ生成関数。
#include "AudioSmokeScenario.h"

#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
namespace Game::Gameplay::Audio
{
    AudioSmokeScenarioPtr CreateAudioSmokeStream(const AudioSmokeOptions&)
    {
        return {};
    }
}
#endif
