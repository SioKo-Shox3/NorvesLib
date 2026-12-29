// タイムラインの動画を共有の再生器で制御する。
#pragma once

#include "Cinematic/ICutsceneHost.h"
#include "Video/VideoTypes.h"

namespace NorvesLib::Modules::Video
{
    class IVideoPlayer;
}

namespace Game::Cutscene
{
    /// 同じ Bridge を使うホスト間で、最後に動画を開いた番号を共有する。
    class CutsceneVideoOwnership final
    {
    public:
        CutsceneVideoOwnership() = default;
        CutsceneVideoOwnership(const CutsceneVideoOwnership&) = delete;
        CutsceneVideoOwnership& operator=(const CutsceneVideoOwnership&) = delete;

    private:
        friend class CutsceneVideo;
        uint64_t m_LastOpenSerial = 0;
    };

    /// GameThread 専用。ホストごとに準備中または表示中のクリップを記録する。
    class CutsceneVideo final
    {
    public:
        explicit CutsceneVideo(CutsceneVideoOwnership& ownership);
        CutsceneVideo(const CutsceneVideo&) = delete;
        CutsceneVideo& operator=(const CutsceneVideo&) = delete;

        void Prepare(const NorvesLib::Modules::Cinematic::TimelineVideoClip& clip);
        [[nodiscard]] NorvesLib::Modules::Cinematic::CutsceneAssetLoadState GetAssetLoadState() const;
        void Apply(const NorvesLib::Modules::Cinematic::Timeline& timeline,
                   const NorvesLib::Modules::Cinematic::EvaluatedVideo& video);
        void SetPaused(bool bPaused);
        void SetSuspended(bool bSuspended);
        void End();

    private:
        using Player = NorvesLib::Modules::Video::IVideoPlayer;
        using State = NorvesLib::Modules::Video::VideoPlaybackState;

        [[nodiscard]] Player* FindPlayer() const;
        [[nodiscard]] Player* GetOwnedPlayer() const;
        [[nodiscard]] State ReadState(const Player& player) const;
        void Open(const NorvesLib::Modules::Cinematic::TimelineVideoClip& clip);
        void Close();
        void StartIfReady(Player& player, State state);
        void UpdatePresentation(Player& player, State state) const;

        CutsceneVideoOwnership& m_Ownership;
        NorvesLib::Modules::Cinematic::EvaluatedVideo m_Clip;
        NorvesLib::Core::Container::String m_OpenedVideoId;
        uint64_t m_OpenSerial = 0;
        bool m_bOpenPending = false;
        bool m_bPaused = false;
        bool m_bSuspended = false;
        mutable bool m_bWarnedModule = false;
        mutable bool m_bWarnedFailure = false;
        bool m_bWarnedSeek = false;
    };
} // namespace Game::Cutscene
