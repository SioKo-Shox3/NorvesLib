// タイムラインの音を論理サウンド層で再生し、カットシーンの終了理由に応じて止める。
#include "CutsceneAudio.h"

#include "Core/Public/Logging/LogMacros.h"

#if defined(NORVES_GAME_AUDIO)
#include "Audio/AudioGameModeOwner.h"
#include "Audio/IAudioModule.h"
#include "Core/Public/Module/ModuleRegistry.h"
#include <cmath>
#endif

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Asset/CookedAudioFormat.h"
#include "Core/Public/Engine/Engine.h"
#endif

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;

#if defined(NORVES_GAME_AUDIO)
    namespace Audio = NorvesLib::Modules::Audio;

    namespace
    {
        constexpr Audio::SoundFade CutsceneAudioStopFade{0.25f, Audio::SoundFadeCurve::Linear};
    }
#endif

    CutsceneAudio::~CutsceneAudio()
    {
        End(CutsceneEndReason::Aborted);
    }

    void CutsceneAudio::PlayCue(const TimelineAudioCue& cue, const CutsceneDispatchContext& context)
    {
#if defined(NORVES_GAME_AUDIO)
        if (auto* audio = Audio::FindAudioModule(Module::GetModuleRegistry()))
        {
            Audio::SoundPlayParams params;
            params.Volume = std::isfinite(cue.Volume) && cue.Volume >= 0.0f ? cue.Volume : 0.0f;
            params.OwnerKey = Audio::GetGameModeOwnerKey(Identity("Cinematic.CutsceneAudio"));

            Audio::SoundInstanceHandle handle;
            if (audio->GetSoundSystem().PlayGlobal(Audio::SoundId(cue.Clip), params, handle) == Audio::AudioResult::Success)
            {
                m_OwnerKey = params.OwnerKey;
                return;
            }
        }
#endif
#if NORVES_ENABLE_LOGGING
        if (m_WarnedClips.emplace(cue.Clip).second)
        {
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=audio_failed clip=%s skipping=%d 音を再生できませんでした。",
                               cue.Clip.c_str(), static_cast<int>(context.bSkipping));
        }
#else
        (void)cue;
        (void)context;
#endif
    }

    void CutsceneAudio::End(CutsceneEndReason reason)
    {
#if defined(NORVES_GAME_AUDIO)
        if (m_OwnerKey == 0)
        {
            return;
        }

        if (auto* audio = Audio::FindAudioModule(Module::GetModuleRegistry()))
        {
            auto& sounds = audio->GetSoundSystem();
            if (reason == CutsceneEndReason::Finished)
            {
                sounds.ReleaseOwner(m_OwnerKey, {-1.0f});
            }
            else
            {
                sounds.StopOwner(m_OwnerKey, CutsceneAudioStopFade);
            }
        }
        m_OwnerKey = 0;
#else
        (void)reason;
#endif
    }

    void CutsceneAudio::CheckLongAudio(const TimelineRequires& requirements)
    {
#if NORVES_BUILD_DEVELOPMENT
        constexpr double CutsceneAudioFullReadLimitSeconds = 60.0;
        if (!Engine::GEngine || requirements.Audio.empty())
        {
            return;
        }

        // Game がクック済み資産の読み込み時に設定したスナップショットを使う。
        const auto assets = Engine::GEngine->GetTerrainSystem().GetAssetSystem();
        if (!assets)
        {
            return;
        }

        for (const auto& id : requirements.Audio)
        {
            // ResolveAsset は音声全体を読むため、同じ資産の確認は 1 回に限る。
            if (!m_CheckedAudio.emplace(id).second)
            {
                continue;
            }

            const auto result = assets->ResolveAsset(id.c_str(), Asset::AssetKind::Audio);
            if (!result.UsedCooked())
            {
                continue;
            }
            const auto parsed = Asset::ParseCookedAudio(result.Blob);
            if (!parsed.Succeeded() || parsed.Audio.SampleRate == 0)
            {
                continue;
            }

            const double seconds = static_cast<double>(parsed.Audio.FrameCount) / parsed.Audio.SampleRate;
            if (seconds > CutsceneAudioFullReadLimitSeconds)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=audio_long asset=%s seconds=%.1f limit=%.1f "
                                   "ストリーミングに対応するまでは PCM16 の音声をすべて読み込むため、長い音声は避けてください。",
                                   id.c_str(), seconds, CutsceneAudioFullReadLimitSeconds);
            }
        }
#else
        (void)requirements;
#endif
    }
} // namespace Game::Cutscene
