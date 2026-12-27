// カットシーンの再生ごとに音の所有キーを割り当て、終了理由に応じて音を放すか止める。
// 開発ビルドでは requires.audio の資産と、再生を試みる音声キューの定義から長い PCM16 音声を検出する。
#include "CutsceneAudio.h"

#include "Core/Public/Logging/LogMacros.h"

#if defined(NORVES_GAME_AUDIO)
#include "Audio/AudioGameModeOwner.h"
#include "Audio/IAudioModule.h"
#include "Core/Public/Module/ModuleRegistry.h"
#include <cmath>
#endif

#if NORVES_BUILD_DEVELOPMENT
#if defined(NORVES_GAME_AUDIO)
#include "Audio/SoundClip.h"
#include <algorithm>
#endif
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
#endif

    namespace
    {
#if NORVES_BUILD_DEVELOPMENT
        constexpr double CutsceneAudioFullReadLimitSeconds = 60.0;
#endif
#if defined(NORVES_GAME_AUDIO)
        constexpr Audio::SoundFade CutsceneAudioStopFade{0.25f, Audio::SoundFadeCurve::Linear};

#if NORVES_BUILD_DEVELOPMENT
        double GetLongestClipSeconds(const Audio::SoundDefinition* definition)
        {
            if (!definition)
            {
                return 0.0;
            }

            // バンクが全体をメモリに読み込む PCM16 のクリップだけを調べる。
            double longestSeconds = 0.0;
            for (const auto& clip : definition->Clips)
            {
                if (clip.IsStream() || !clip.IsValid() || clip.GetFormat().SampleRate == 0)
                {
                    continue;
                }
                const double seconds = static_cast<double>(clip.GetFrameCount()) / clip.GetFormat().SampleRate;
                longestSeconds = (std::max)(longestSeconds, seconds);
            }
            return longestSeconds;
        }
#endif
#endif
    } // namespace

    CutsceneAudio::CutsceneAudio()
    {
#if defined(NORVES_GAME_AUDIO)
        // GameThread だけで通し番号を進め、モードの所有キーを示す最上位ビットを保つ。
        static uint64_t serial = 0;
        const uint64_t base = Audio::GetGameModeOwnerKey(Identity("Cinematic.CutsceneAudio"));
        m_OwnerKey = (base + ++serial) | (1ull << 63);
#endif
    }

    CutsceneAudio::~CutsceneAudio()
    {
        End(CutsceneEndReason::Aborted);
    }

    void CutsceneAudio::PlayCue(const TimelineAudioCue& cue, const CutsceneDispatchContext& context)
    {
#if defined(NORVES_GAME_AUDIO)
        if (auto* audio = Audio::FindAudioModule(Module::GetModuleRegistry()))
        {
            auto& sounds = audio->GetSoundSystem();
            const Audio::SoundId soundId(cue.Clip);
#if NORVES_BUILD_DEVELOPMENT
            // 再生中にバンクの定義が変わることがあるため、キューごとに長さを調べる。
            const double longestSeconds = GetLongestClipSeconds(sounds.FindDefinition(soundId));
            if (longestSeconds > CutsceneAudioFullReadLimitSeconds && m_WarnedSounds.emplace(soundId).second)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=audio_long sound=%s seconds=%.1f limit=%.1f "
                                   "PCM16 の音声はすべてメモリに読み込みます。長い音声は Vorbis で cook するとストリーム再生できます。",
                                   soundId.ToString().c_str(), longestSeconds, CutsceneAudioFullReadLimitSeconds);
            }
#endif
            Audio::SoundPlayParams params;
            params.Volume = std::isfinite(cue.Volume) && cue.Volume >= 0.0f ? cue.Volume : 0.0f;
            params.OwnerKey = m_OwnerKey;

            Audio::SoundInstanceHandle handle;
            if (sounds.PlayGlobal(soundId, params, handle) == Audio::AudioResult::Success)
            {
                m_bHasPlayed = true;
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
        if (!m_bHasPlayed)
        {
            return;
        }

        if (auto* audio = Audio::FindAudioModule(Module::GetModuleRegistry()))
        {
            auto& sounds = audio->GetSoundSystem();
            if (reason == CutsceneEndReason::Finished)
            {
                // 通常終了後もループ音が鳴り続けないよう、各定義の既定のフェードで止める。
                // ループしない音は途中で途切れないよう、持ち主を外して最後まで鳴らす。
                sounds.ReleaseOwner(m_OwnerKey, {-1.0f});
            }
            else
            {
                // スキップや中断の後に音が残らないよう、この再生の音をすべてフェードで止める。
                sounds.StopOwner(m_OwnerKey, CutsceneAudioStopFade);
            }
        }
        m_bHasPlayed = false;
#else
        (void)reason;
#endif
    }

    void CutsceneAudio::CheckLongAudio(const TimelineRequires& requirements)
    {
#if NORVES_BUILD_DEVELOPMENT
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
            if (!parsed.Succeeded() || parsed.Audio.Codec != Asset::CookedAudioCodec::Pcm16 || parsed.Audio.SampleRate == 0)
            {
                continue;
            }

            const double seconds = static_cast<double>(parsed.Audio.FrameCount) / parsed.Audio.SampleRate;
            if (seconds > CutsceneAudioFullReadLimitSeconds)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=audio_long asset=%s seconds=%.1f limit=%.1f "
                                   "PCM16 の音声はすべてメモリに読み込みます。長い音声は Vorbis で cook するとストリーム再生できます。",
                                   id.c_str(), seconds, CutsceneAudioFullReadLimitSeconds);
            }
        }
#else
        (void)requirements;
#endif
    }
} // namespace Game::Cutscene
