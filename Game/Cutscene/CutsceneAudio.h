// カットシーンの再生ごとに音の所有キーを分け、終了時にその回の音だけを処理する。
// 開発ビルドでは requires.audio の資産と、音声キューが指定する定義のクリップの長さを確認する。
#pragma once

#include "Cinematic/ICutsceneHost.h"
#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Text/IdentityPool.h"

namespace Game::Cutscene
{
    /// GameThread 専用。カットシーンのホストが 1 つ所有する。
    /// ISoundSystem には再生位置を保つ一時停止がないため、カットシーンの一時停止中も音は進む。
    class CutsceneAudio final
    {
    public:
        CutsceneAudio();
        ~CutsceneAudio();
        CutsceneAudio(const CutsceneAudio&) = delete;
        CutsceneAudio& operator=(const CutsceneAudio&) = delete;

        /// スキップ時もプレイヤーから届いた音は再生する。
        void PlayCue(const NorvesLib::Modules::Cinematic::TimelineAudioCue& cue,
                     const NorvesLib::Modules::Cinematic::CutsceneDispatchContext& context);

        /// 通常終了時はループ音を各定義の既定のフェードで止め、ループしない音は持ち主を外して最後まで鳴らす。
        /// スキップや中断のときは、この再生の音をすべてフェードで止める。
        void End(NorvesLib::Modules::Cinematic::CutsceneEndReason reason);

        /// 開発ビルドで requires.audio にあるクック済み音声が上限を超えていれば警告する。
        void CheckLongAudio(const NorvesLib::Modules::Cinematic::TimelineRequires& requirements);

    private:
        using IdSet = NorvesLib::Core::Container::UnorderedSet<NorvesLib::Core::Identity,
                                                              NorvesLib::Core::Identity::Hasher>;

#if defined(NORVES_GAME_AUDIO)
        uint64_t m_OwnerKey = 0;
        bool m_bHasPlayed = false;
#endif
#if NORVES_ENABLE_LOGGING
        IdSet m_WarnedClips;
#endif
#if NORVES_BUILD_DEVELOPMENT
        IdSet m_CheckedAudio;
#if defined(NORVES_GAME_AUDIO)
        IdSet m_WarnedSounds;
#endif
#endif
    };
} // namespace Game::Cutscene
