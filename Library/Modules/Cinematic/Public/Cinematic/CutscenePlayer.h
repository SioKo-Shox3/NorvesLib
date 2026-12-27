// カットシーンの再生時刻、アクターの借用、カメラの所有をゲームスレッドで管理する。
#pragma once

#include "Cinematic/ActorBinding.h"
#include "Cinematic/CutsceneFrameWriter.h"
#include "Cinematic/ICutsceneHost.h"
#include "Cinematic/TimelineEvaluator.h"

namespace NorvesLib::Modules::Cinematic
{
    enum class CutscenePlayerState : uint8_t { Idle, Preparing, Playing, Paused, Finished, Skipped, Aborted };

    struct CutscenePlayerSettings
    {
        /// 準備中の暗転に入り、暗転から戻るときのブレンド。
        BlendSpec PreparingFade{0.25f, BlendCurve::Linear};
        /// 通し再生を終えてゲームカメラに戻るときのブレンド。
        BlendSpec EndBlendOut{0.5f, BlendCurve::EaseInOut};
        /// スキップでゲームカメラに戻るときのブレンド。
        BlendSpec SkipBlendOut{};
        /// 中断でゲームカメラに戻るときのブレンド。
        BlendSpec AbortBlendOut{};
    };

    /// GameThread 専用。ホストはプレイヤーより長く生存すること。
    class CutscenePlayer
    {
    public:
        /// カメラのブレンド設定を保存し、待機状態で開始する。
        explicit CutscenePlayer(const CutscenePlayerSettings& settings = {});
        /// 活動中の再生を中断し、アクターとカメラを返す。
        ~CutscenePlayer();
        /// 借用の所有者を一つに保つため、コピーを禁止する。
        CutscenePlayer(const CutscenePlayer&) = delete;
        /// 借用の所有者を上書きできないよう、コピー代入を禁止する。
        CutscenePlayer& operator=(const CutscenePlayer&) = delete;
        /// コールバックの参照先を保つため、ムーブを禁止する。
        CutscenePlayer(CutscenePlayer&&) = delete;
        /// コールバックの参照先を保つため、ムーブ代入を禁止する。
        CutscenePlayer& operator=(CutscenePlayer&&) = delete;

        /// 待機中または終了後にタイムラインを引き取り、資源の準備を開始する。
        bool Play(Timeline timeline, ICutsceneHost& host);
        /// ゲームの時間倍率を掛ける前の経過秒数で、準備または再生を進める。
        void Tick(float unscaledDeltaSeconds);
        /// 連番の書き出しなど、決めた tick ちょうどへ進めるときに使う。再生中に限り、区間内のイベントも送る。
        /// ジャンプがあれば、飛び先から残りの tick 数だけ進める。
        bool AdvanceTo(TimelineTick tick);
        /// 再生中なら現在の時刻で一時停止する。
        /// 状態が変わったときだけホストへ通知する。
        bool Pause();
        /// 一時停止中なら再生を再開する。
        /// 状態が変わったときだけホストへ通知する。
        bool Resume();
        /// 再生中または一時停止中に、イベントを送らず指定時刻の状態を反映する。
        bool Seek(TimelineTick tick);
        /// 再生中か一時停止中に、アクターの一覧と requires が同じタイムラインへ差し替え、今の時刻を新しい長さで丸めて
        /// event を出さずに反映する（Seek と同じ経路）。編集の道具が借用を保ったまま編集の結果を見せるために使う。
        /// 外したトラックの効果を残さないように、反映の前に借りているアクターの位置・回転・表示を借用前の値へ戻す。
        /// アクターの一覧（名前・出どころ・資産・終わりの扱い）か requires が違う、状態が合わない、ホストの処理中からの再入なら、
        /// 差し替えずに false を返す。そのときは呼び出し側が Abort してから Play し直す。
        bool ReplaceTimeline(Timeline timeline);
        /// 終端の状態を書いてから、onSkip=run のイベントは最後に通った順に、音は最初に通った順に 1 回ずつ送る。
        /// 終端に届かなければ何も送らずに中断する。準備中なら実行を予約する。
        bool Skip();
        /// 活動中の再生を中断する。ホストの処理中は安全に返却できるまで保留する。
        void Abort();

        /// タイムライン内の再生倍率を設定する。負数と非有限値は 0 とする。
        void SetPlaybackRate(double rate);
        /// 現在の再生倍率を返す。
        [[nodiscard]] double GetPlaybackRate() const { return m_PlaybackRate; }
        /// 呼び出し側が所有する分岐の解決先を設定する。nullptr で解除する。
        void SetBranchResolver(ICutsceneBranchResolver* resolver) { m_Resolver = resolver; }
        /// 現在の再生状態を返す。
        [[nodiscard]] CutscenePlayerState GetState() const { return m_State; }
        /// 現在のタイムライン上の時刻を返す。
        [[nodiscard]] TimelineTick GetTick() const { return m_Tick; }
        /// 準備中、再生中、一時停止中のいずれかなら true を返す。
        [[nodiscard]] bool IsActive() const;
        /// 完了、スキップ、中断のいずれかで終了したら true を返す。
        [[nodiscard]] bool IsEnded() const;
        /// 最後に反映したフレームを返す。初回の反映前は既定値を返す。
        [[nodiscard]] const EvaluatedFrame& GetLastFrame() const { return m_Frame; }
        /// プレイヤーが所有するタイムラインを返す。再生終了後も参照できる。
        [[nodiscard]] const Timeline& GetTimeline() const { return m_Timeline; }

    private:
        /// ホストのコールバックからの再入なら記録し、操作を拒否する。
        bool RejectReentry(const char* operation) const;
        /// 保留された中断を処理したら true を返す。
        bool ApplyPendingAbort();
        /// 資源の準備が整ったら、予約されたスキップを実行するか先頭フレームを反映する。
        void TickPreparing();
        /// 端数を次回に持ち越しながら実時間を整数 tick に換算する。
        TimelineTick ConsumeTicks(float unscaledDeltaSeconds);
        /// 区間内のイベントを送り、到達した時刻の状態を反映する。
        void Advance(TimelineTick budget);
        /// 寿命のキーを反映して終端の状態を書く。
        /// onSkip=run のイベントは最後に通った順に、音は最初に通った順に 1 回ずつ送り、Skipped で終える。
        /// 終端に届かなければ何も送らずに Aborted で終える。
        void RunSkip();
        /// 現在の時刻を評価してホストに書き込む。
        /// スキップ終端だけ bKeepShotWhenInactive を指定し、非アクティブ時のショットの解放を EndPlayback に任せる。
        void WriteFrame(bool discontinuity, bool bKeepShotWhenInactive = false);
        /// アクターとカメラの返却後、ホストへ一度だけ終了を通知する。
        void EndPlayback(CutsceneEndReason reason);

        CutscenePlayerSettings m_Settings;
        Timeline m_Timeline;
        EvaluatedFrame m_Frame;
        ActorBinding m_Actors;
        CutsceneFrameWriter m_Writer;
        ICutsceneHost* m_Host = nullptr;
        ICutsceneBranchResolver* m_Resolver = nullptr;
        CutscenePlayerState m_State = CutscenePlayerState::Idle;
        TimelineTick m_Tick = 0;
        double m_TickRemainder = 0.0;
        double m_PlaybackRate = 1.0;
        bool m_bBusy = false;
        bool m_bSkipPending = false;
        bool m_bAbortPending = false;
    };
} // namespace NorvesLib::Modules::Cinematic
