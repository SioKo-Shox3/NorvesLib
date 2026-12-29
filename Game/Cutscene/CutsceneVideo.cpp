// 動画の先読み、再生と全画面表示をクリップの区間に合わせる。
#include "CutsceneVideo.h"

#include "Core/Public/Logging/LogMacros.h"
#include "Video/IVideoModule.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;
    namespace Video = NorvesLib::Modules::Video;

    namespace
    {
        const TimelineVideoClip* FindClip(const Timeline& timeline, int32_t trackIndex, int32_t clipIndex)
        {
            if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= timeline.Tracks.size())
                return nullptr;

            const auto& track = timeline.Tracks[trackIndex];
            if (track.Kind != TimelineTrackKind::VideoClip || clipIndex < 0 ||
                static_cast<size_t>(clipIndex) >= track.Video.Clips.size())
                return nullptr;

            return &track.Video.Clips[clipIndex];
        }
    } // 無名名前空間

    CutsceneVideo::CutsceneVideo(CutsceneVideoOwnership& ownership)
        : m_Ownership(ownership)
    {
    }

    CutsceneVideo::Player* CutsceneVideo::FindPlayer() const
    {
        auto* module = Video::FindVideoModule(Module::GetModuleRegistry());
        if (module && (module->GetPhase() == Module::EModulePhase::Initialized ||
                       module->GetPhase() == Module::EModulePhase::Running))
        {
            return &module->GetPlayer();
        }
        if (!m_bWarnedModule)
        {
            m_bWarnedModule = true;
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=video_unavailable 動画モジュールを利用できないため、動画なしで再生を続けます。");
        }
        return nullptr;
    }

    CutsceneVideo::Player* CutsceneVideo::GetOwnedPlayer() const
    {
        // 別のホストが開いた動画を一時停止したり閉じたりしない。
        return m_OpenSerial != 0 && m_OpenSerial == m_Ownership.m_LastOpenSerial ? FindPlayer() : nullptr;
    }

    CutsceneVideo::State CutsceneVideo::ReadState(const Player& player) const
    {
        const auto status = player.GetStatus();
        if (status.State == State::Failed && !m_bWarnedFailure)
        {
            m_bWarnedFailure = true;
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=video_failed clip=%d reason=%s 動画を再生できませんでした。",
                               m_Clip.ClipIndex, Video::ToString(status.Error));
        }
        return status.State;
    }

    void CutsceneVideo::Open(const TimelineVideoClip& clip)
    {
        auto* player = FindPlayer();
        if (!player)
        {
            m_Clip = {};
            return;
        }

        m_OpenedVideoId = clip.Video;
        Video::VideoPlaybackDesc desc;
        desc.LogicalPath = clip.Video;
        desc.Volume = clip.Volume;
        // Open は失敗した場合も直前の動画を閉じる。
        ++m_Ownership.m_LastOpenSerial;
        if (player->Open(desc))
            m_OpenSerial = m_Ownership.m_LastOpenSerial;
        else
            (void)ReadState(*player);
    }

    void CutsceneVideo::Close()
    {
        if (auto* player = GetOwnedPlayer())
        {
            (void)ReadState(*player);
            player->Close();
        }
        m_OpenedVideoId.clear();
        m_OpenSerial = 0;
        m_bOpenPending = false;
        m_Clip = {};
        m_bWarnedFailure = false;
    }

    void CutsceneVideo::Prepare(const TimelineVideoClip& clip)
    {
        Close();
        // 準備時に届くのは先頭のクリップだけ。トラックの添字は初回の反映で確定する。
        m_Clip.ClipIndex = 0;
        Open(clip);
    }

    CutsceneAssetLoadState CutsceneVideo::GetAssetLoadState() const
    {
        const auto* player = GetOwnedPlayer();
        return player && ReadState(*player) == State::Preparing
                   ? CutsceneAssetLoadState::Loading : CutsceneAssetLoadState::Ready;
    }

    void CutsceneVideo::StartIfReady(Player& player, State state)
    {
        // 準備中に再生を予約すると、その後の一時停止を反映できない。
        if (!m_Clip.bActive || m_bPaused || state != State::Prepared)
            return;

        if (!m_bWarnedSeek && m_Clip.ClipTime > TimelineTicksPerSecond / 10)
        {
            m_bWarnedSeek = true;
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=video_seek clip=%d 動画の途中からは再生できないため、先頭から再生します。",
                               m_Clip.ClipIndex);
        }
        player.Play();
    }

    void CutsceneVideo::UpdatePresentation(Player& player, State state) const
    {
        // 再生が先に終わったときも、クリップの終端まで最後のフレームを残す。
        const bool visible = m_Clip.bActive && !m_bSuspended && state != State::Failed && state != State::Idle;
        player.SetPresentation({visible, m_Clip.Opacity});
    }

    void CutsceneVideo::Apply(const Timeline& timeline, const EvaluatedVideo& video)
    {
        if (!video.bActive && m_Clip.ClipIndex < 0)
            return;

        if (m_Clip.TrackIndex < 0 && m_Clip.ClipIndex == 0)
        {
            for (size_t i = 0; i < timeline.Tracks.size(); ++i)
            {
                const auto& track = timeline.Tracks[i];
                if (track.Kind == TimelineTrackKind::VideoClip && !track.Video.Clips.empty())
                {
                    m_Clip.TrackIndex = static_cast<int32_t>(i);
                    break;
                }
            }
        }

        auto target = video;
        if (!video.bActive)
        {
            target.TrackIndex = m_Clip.TrackIndex;
            target.ClipIndex = m_Clip.ClipIndex;
            if (m_Clip.bActive)
            {
                const auto* previous = FindClip(timeline, target.TrackIndex, target.ClipIndex);
                if (!previous)
                {
                    Close();
                    return;
                }

                // 空き区間の評価には時刻がないため、直前のクリップの終端を基準にする。
                const auto& clips = timeline.Tracks[target.TrackIndex].Video.Clips;
                size_t next = static_cast<size_t>(target.ClipIndex) + 1;
                while (next < clips.size() && clips[next].Start <= previous->End)
                    ++next;

                // スキップではこのまま終了するため、先読みは次の反映まで待つ。
                Close();
                if (next < clips.size())
                {
                    m_Clip.TrackIndex = target.TrackIndex;
                    m_Clip.ClipIndex = static_cast<int32_t>(next);
                    m_bOpenPending = true;
                }
                return;
            }
        }

        const auto* clip = FindClip(timeline, target.TrackIndex, target.ClipIndex);
        if (!clip)
        {
            Close();
            return;
        }

        const bool changed = target.TrackIndex != m_Clip.TrackIndex || target.ClipIndex != m_Clip.ClipIndex ||
                             clip->Video != m_OpenedVideoId;
        auto* player = GetOwnedPlayer();
        auto state = player ? ReadState(*player) : State::Idle;
        const bool reopen = m_bOpenPending || changed || (m_OpenSerial != 0 && state == State::Idle);
        if (reopen)
            Close();

        m_Clip = target;
        if (reopen)
        {
            Open(*clip);
            player = GetOwnedPlayer();
            state = player ? ReadState(*player) : State::Idle;
        }
        if (player)
        {
            StartIfReady(*player, state);
            UpdatePresentation(*player, state);
        }
    }

    void CutsceneVideo::SetPaused(bool bPaused)
    {
        m_bPaused = bPaused;
        if (auto* player = GetOwnedPlayer())
        {
            const auto state = ReadState(*player);
            if (bPaused && state == State::Playing)
                player->Pause();
            else if (!bPaused && state == State::Paused)
                player->Resume();
            else if (!bPaused)
                StartIfReady(*player, state);
        }
    }

    void CutsceneVideo::SetSuspended(bool bSuspended)
    {
        m_bSuspended = bSuspended;
        if (auto* player = GetOwnedPlayer())
            UpdatePresentation(*player, ReadState(*player));
    }

    void CutsceneVideo::End()
    {
        Close();
        m_bPaused = false;
        m_bSuspended = false;
    }
} // namespace Game::Cutscene
