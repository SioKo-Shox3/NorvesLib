// カットシーンの準備、再生、終了を進め、コールバック中の中断を安全な区切りで処理する。
#include "Cinematic/CutscenePlayer.h"

#include "Cinematic/CutsceneAdvance.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        // ホストを呼ぶ操作の間だけ、プレイヤーへの再入を検出する。
        struct PlaybackOperation
        {
            explicit PlaybackOperation(bool& busy) : Busy(busy) { Busy = true; }
            ~PlaybackOperation() { Busy = false; }
            bool& Busy;
        };

        bool HasSameActorsAndAssets(const Timeline& current, const Timeline& replacement)
        {
            if (current.Actors.size() != replacement.Actors.size())
                return false;
            for (size_t i = 0; i < current.Actors.size(); ++i)
            {
                const auto& a = current.Actors[i];
                const auto& b = replacement.Actors[i];
                if (a.Name != b.Name || a.Source != b.Source || a.Asset != b.Asset || a.OnEnd != b.OnEnd)
                    return false;
            }
            return current.Requires.Models == replacement.Requires.Models &&
                   current.Requires.Clips == replacement.Requires.Clips &&
                   current.Requires.Audio == replacement.Requires.Audio &&
                   current.Requires.Videos == replacement.Requires.Videos;
        }
    }

    CutscenePlayer::CutscenePlayer(const CutscenePlayerSettings& settings) : m_Settings(settings) {}

    CutscenePlayer::~CutscenePlayer()
    {
        Abort();
    }

    bool CutscenePlayer::IsActive() const
    {
        return m_State == CutscenePlayerState::Preparing || m_State == CutscenePlayerState::Playing ||
               m_State == CutscenePlayerState::Paused;
    }

    bool CutscenePlayer::IsEnded() const
    {
        return m_State == CutscenePlayerState::Finished || m_State == CutscenePlayerState::Skipped ||
               m_State == CutscenePlayerState::Aborted;
    }

    bool CutscenePlayer::RejectReentry([[maybe_unused]] const char* operation) const
    {
        if (m_bBusy)
        {
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_PLAYER reentry=1 operation=%s コールバック中の再生操作を無視しました。", operation);
        }
        return m_bBusy;
    }

    bool CutscenePlayer::Play(Timeline timeline, ICutsceneHost& host)
    {
        if (RejectReentry("Play") || IsActive())
            return false;

        PlaybackOperation operation(m_bBusy);
        m_Timeline = std::move(timeline);
        m_Frame = {};
        m_Actors.Reset();
        m_Writer.Reset();
        m_Tick = 0;
        m_TickRemainder = 0.0;
        m_bSkipPending = false;
        m_bAbortPending = false;
        m_Host = &host;
        m_State = CutscenePlayerState::Preparing;
        host.RequestAssets(m_Timeline.Requires);
        for (const auto& track : m_Timeline.Tracks)
        {
            if (track.Kind == TimelineTrackKind::VideoClip && !track.Video.Clips.empty())
            {
                host.PrepareVideo(track.Video.Clips.front());
                break;
            }
        }
        ApplyPendingAbort();
        return true;
    }

    void CutscenePlayer::Tick(float unscaledDeltaSeconds)
    {
        if (RejectReentry("Tick") || !IsActive())
            return;

        PlaybackOperation operation(m_bBusy);
        if (m_State == CutscenePlayerState::Preparing)
        {
            TickPreparing();
            return;
        }
        m_Actors.ValidateLiveness(*m_Host);
        if (ApplyPendingAbort() || m_State == CutscenePlayerState::Paused)
            return;

        const TimelineTick ticks = ConsumeTicks(unscaledDeltaSeconds);
        if (ticks > 0)
            Advance(ticks);
    }

    bool CutscenePlayer::AdvanceTo(TimelineTick tick)
    {
        if (RejectReentry("AdvanceTo") || m_State != CutscenePlayerState::Playing || tick < m_Tick || tick > m_Timeline.Duration)
            return false;
        if (tick == m_Tick)
            return true;

        PlaybackOperation operation(m_bBusy);
        m_Actors.ValidateLiveness(*m_Host);
        if (!ApplyPendingAbort())
        {
            m_TickRemainder = 0.0;
            Advance(tick - m_Tick);
        }
        return true;
    }

    void CutscenePlayer::TickPreparing()
    {
        const auto loadState = m_Host->GetAssetLoadState();
        if (ApplyPendingAbort())
            return;
        switch (loadState)
        {
        case CutsceneAssetLoadState::Loading:
            m_Writer.BeginPreparingFade(*m_Host, m_Settings.PreparingFade);
            ApplyPendingAbort();
            return;
        case CutsceneAssetLoadState::Failed:
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_PLAYER asset_failed=1 資源の読み込みに失敗したため再生を中断します。");
            EndPlayback(CutsceneEndReason::Aborted);
            return;
        case CutsceneAssetLoadState::Ready:
            break;
        }

        // Resolve だけで生成済みのアクターも、BorrowAll を終えてからなら ReturnAll で回収できる。
        m_Actors.Resolve(*m_Host, m_Timeline);
        m_Actors.BorrowAll(*m_Host);
        if (ApplyPendingAbort())
            return;
        m_Tick = 0;
        m_TickRemainder = 0.0;
        m_State = CutscenePlayerState::Playing;
        if (m_bSkipPending)
        {
            m_bSkipPending = false;
            RunSkip();
            return;
        }
        WriteFrame(false);
        ApplyPendingAbort();
    }

    TimelineTick CutscenePlayer::ConsumeTicks(float unscaledDeltaSeconds)
    {
        if (!std::isfinite(unscaledDeltaSeconds) || unscaledDeltaSeconds <= 0.0f)
            return 0;
        const double exact = static_cast<double>(unscaledDeltaSeconds) * m_PlaybackRate * TimelineTicksPerSecond + m_TickRemainder;
        // 2^63 以上（積が無限大の場合を含む）は整数への変換と端数の減算より先に扱う。
        if (exact >= -static_cast<double>(std::numeric_limits<TimelineTick>::min()))
        {
            m_TickRemainder = 0.0;
            return std::numeric_limits<TimelineTick>::max();
        }
        const double whole = std::floor(exact);
        m_TickRemainder = exact - whole;
        return static_cast<TimelineTick>(whole);
    }

    void CutscenePlayer::SetPlaybackRate(double rate)
    {
        if (!std::isfinite(rate) || rate < 0.0)
        {
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_PLAYER invalid_rate=1 再生倍率が無効なため 0 に設定しました。");
            rate = 0.0;
        }
        m_PlaybackRate = rate;
    }

    bool CutscenePlayer::Pause()
    {
        if (RejectReentry("Pause") || m_State != CutscenePlayerState::Playing)
            return false;
        PlaybackOperation operation(m_bBusy);
        m_State = CutscenePlayerState::Paused;
        m_Host->OnPlaybackPauseChanged(true);
        ApplyPendingAbort();
        return true;
    }

    bool CutscenePlayer::Resume()
    {
        if (RejectReentry("Resume") || m_State != CutscenePlayerState::Paused)
            return false;
        PlaybackOperation operation(m_bBusy);
        m_State = CutscenePlayerState::Playing;
        m_Host->OnPlaybackPauseChanged(false);
        ApplyPendingAbort();
        return true;
    }

    bool CutscenePlayer::Seek(TimelineTick tick)
    {
        if (RejectReentry("Seek") || (m_State != CutscenePlayerState::Playing && m_State != CutscenePlayerState::Paused))
            return false;
        PlaybackOperation operation(m_bBusy);
        m_Tick = std::clamp(tick, TimelineTick{0}, std::max(m_Timeline.Duration, TimelineTick{0}));
        m_TickRemainder = 0.0;
        m_Actors.ValidateLiveness(*m_Host);
        if (!ApplyPendingAbort())
        {
            WriteFrame(true);
            ApplyPendingAbort();
        }
        return true;
    }

    bool CutscenePlayer::ReplaceTimeline(Timeline timeline)
    {
        if (RejectReentry("ReplaceTimeline") || (m_State != CutscenePlayerState::Playing && m_State != CutscenePlayerState::Paused))
            return false;
        if (!HasSameActorsAndAssets(m_Timeline, timeline))
            return false;

        PlaybackOperation operation(m_bBusy);
        m_Timeline = std::move(timeline);
        m_Tick = std::clamp(m_Tick, TimelineTick{0}, std::max(m_Timeline.Duration, TimelineTick{0}));
        m_TickRemainder = 0.0;
        m_Actors.ValidateLiveness(*m_Host);
        if (!ApplyPendingAbort())
        {
            m_Actors.RestoreBorrowed(*m_Host);
            WriteFrame(true);
            ApplyPendingAbort();
        }
        return true;
    }

    bool CutscenePlayer::Skip()
    {
        if (RejectReentry("Skip") || !IsActive())
            return false;
        if (m_State == CutscenePlayerState::Preparing)
        {
            m_bSkipPending = true;
            return true;
        }
        PlaybackOperation operation(m_bBusy);
        m_Actors.ValidateLiveness(*m_Host);
        if (!ApplyPendingAbort())
            RunSkip();
        return true;
    }

    void CutscenePlayer::Advance(TimelineTick budget)
    {
        const auto result = AdvanceCutscene(m_Timeline, m_Tick, budget, *m_Host, m_Resolver, m_Actors);
        if (ApplyPendingAbort())
            return;
        if (result.bJumpLimitExceeded)
        {
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_PLAYER jump_limit=1 ジャンプ回数の上限に達したため再生を中断します。");
            EndPlayback(CutsceneEndReason::Aborted);
            return;
        }
        m_Tick = result.Position;
        WriteFrame(result.bJumped);
        if (!ApplyPendingAbort() && result.bReachedEnd)
            EndPlayback(CutsceneEndReason::Finished);
    }

    void CutscenePlayer::RunSkip()
    {
        Container::VariableArray<TimelineEventRef> items;
        const bool reachedEnd = CollectCutsceneSkipPath(m_Timeline, m_Tick, *m_Host, m_Resolver, items);
        if (ApplyPendingAbort())
            return;
        if (!reachedEnd)
        {
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_PLAYER skip_unresolved=1 スキップの経路が終端に届かないため再生を中断します。");
            EndPlayback(CutsceneEndReason::Aborted);
            return;
        }

        for (const auto& ref : items)
        {
            if (ref.Kind != TimelineTrackKind::Lifecycle)
                continue;
            const auto& key = m_Timeline.Tracks[ref.TrackIndex].Lifecycle.Keys[ref.ItemIndex];
            const auto handle = m_Actors.GetUsableHandle(m_Timeline.FindActorIndex(key.Actor));
            if (handle.IsValid())
                m_Host->ApplyLifecycle(handle, key.Action, {ref.Tick, true});
        }
        if (ApplyPendingAbort())
            return;

        m_Tick = std::max(m_Timeline.Duration, TimelineTick{0});
        m_TickRemainder = 0.0;
        WriteFrame(true, /*bKeepShotWhenInactive=*/true);
        if (ApplyPendingAbort())
            return;

        for (const auto& ref : items)
        {
            const auto& track = m_Timeline.Tracks[ref.TrackIndex];
            if (ref.Kind == TimelineTrackKind::Event)
                m_Host->DispatchEvent(track.Event.Events[ref.ItemIndex], {ref.Tick, true});
            else if (ref.Kind == TimelineTrackKind::Audio)
                m_Host->PlayAudioCue(track.Audio.Cues[ref.ItemIndex], {ref.Tick, true});
        }
        if (!ApplyPendingAbort())
            EndPlayback(CutsceneEndReason::Skipped);
    }

    void CutscenePlayer::WriteFrame(bool discontinuity, bool bKeepShotWhenInactive)
    {
        TimelineEvaluator::Evaluate(m_Timeline, m_Tick, m_Frame);
        m_Writer.Write(*m_Host, m_Timeline, m_Frame, m_Actors, discontinuity, bKeepShotWhenInactive);
    }

    void CutscenePlayer::Abort()
    {
        if (!IsActive())
            return;
        if (m_bBusy)
        {
            m_bAbortPending = true;
            return;
        }
        PlaybackOperation operation(m_bBusy);
        EndPlayback(CutsceneEndReason::Aborted);
    }

    bool CutscenePlayer::ApplyPendingAbort()
    {
        if (!m_bAbortPending)
            return false;
        EndPlayback(CutsceneEndReason::Aborted);
        return true;
    }

    void CutscenePlayer::EndPlayback(CutsceneEndReason reason)
    {
        m_Actors.ReturnAll(*m_Host, reason);
        // 返却中に届いた中断は、返却を繰り返さず、残るカメラの解放と終了通知に反映する。
        if (m_bAbortPending)
            reason = CutsceneEndReason::Aborted;
        const BlendSpec* blendOut = &m_Settings.AbortBlendOut;
        if (reason == CutsceneEndReason::Finished)
            blendOut = &m_Settings.EndBlendOut;
        else if (reason == CutsceneEndReason::Skipped)
            blendOut = &m_Settings.SkipBlendOut;
        const bool released = m_Writer.ReleaseCamera(*m_Host, *blendOut);
        if (!released && reason == CutsceneEndReason::Skipped && !m_bAbortPending)
            m_Host->Cut();

        if (m_bAbortPending)
            reason = CutsceneEndReason::Aborted;
        // 通知の開始時に理由を確定し、通知中の再入で二重に終了させない。
        m_Host->OnCutsceneEnded(reason);
        switch (reason)
        {
        case CutsceneEndReason::Finished: m_State = CutscenePlayerState::Finished; break;
        case CutsceneEndReason::Skipped:  m_State = CutscenePlayerState::Skipped;  break;
        case CutsceneEndReason::Aborted:  m_State = CutscenePlayerState::Aborted;  break;
        }
        m_Host = nullptr;
        m_bAbortPending = false;
        m_bSkipPending = false;
    }
} // namespace NorvesLib::Modules::Cinematic
