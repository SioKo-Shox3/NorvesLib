// カットシーンの再生要求と終了結果を枠番号と世代で管理する。
#pragma once

#include "Cinematic/ICutsceneHost.h"
#include "Container/FixedArray.h"
#include "GameMode/GameModeId.h"

#include <cstdint>

namespace NorvesLib::Modules::Cinematic
{
    class CutscenePlayer;

    /// 1 回の再生要求を識別する。世代 0 は無効。
    struct CutscenePlaybackHandle
    {
        uint32_t Slot = UINT32_MAX;
        uint32_t Generation = 0;

        /// 枠番号と世代の形式だけを調べる。現在の世代との照合は再生表が行う。
        [[nodiscard]] bool IsValid() const { return Slot != UINT32_MAX && Generation != 0; }
        bool operator==(const CutscenePlaybackHandle&) const = default;
    };

    enum class CutscenePlaybackState : uint8_t { Pending, Playing, Ended };

    /// GameThread 専用。プレイヤーが終わった時点で、EndPlayback による記録を待たずに終了として扱う。
    /// スクリプトが次の Tick で終了を確認できるよう、モードを Pop しても世代を進めない。
    /// 枠の再利用か Reset までは IsFinished が true を返し、終了理由も取得できる。
    /// 世代が変わると、古いハンドルの IsValid、IsPlaying、IsFinished、Skip はすべて false を返す。
    class CutscenePlaybackRegistry
    {
    public:
        static constexpr uint32_t MaxSlots = 64;

        /// カットシーンの再生時に積むゲームモードの ID を記録する。
        void SetGameModeId(Core::GameMode::GameModeId id);
        /// 有効なゲームモードの ID があれば outId に書き込む。
        [[nodiscard]] bool TryGetGameModeId(Core::GameMode::GameModeId& outId) const;

        /// 再生要求を開始待ちにする。空きがなければ、最も早く終了を記録した枠の世代を進めて再利用する。
        /// 再利用できる枠もなければ警告し、無効なハンドルを返す。
        [[nodiscard]] CutscenePlaybackHandle Request(const Core::Identity& cutsceneId);
        /// 指定した要求が開始待ちなら Aborted で終える。
        void Cancel(CutscenePlaybackHandle handle);
        /// 遷移の待ち行列が空になった後に呼ぶ。まだ開始待ちの要求はモードが作られなかったものとして、
        /// 世代を変えずにすべて Aborted で終える。
        void AbortPendingRequests();
        /// 遷移の待ち行列が空のとき、再生を要求する直前に呼ぶ。世代を変えずに開始待ちの要求を Aborted で終える。
        /// 遷移の途中で呼ばれると処理中の要求もまだ開始待ちに見えるため、最後に確保した 1 件は残す。
        void AbortPendingRequestsExceptLatest();
        /// 遷移の待ち行列を処理する前に呼び、その時点で開始待ちの要求だけに印を付ける。
        void MarkPendingRequests();
        /// 遷移の待ち行列を処理した後に呼ぶ。印を付けた要求のうち、まだ開始待ちのものだけを
        /// 世代を変えずに Aborted で終え、すべての印を消す。
        void AbortMarkedPendingRequests();
        /// 指定した枠の世代と台本 ID が一致し、開始待ちなら再生中にして request を返す。それ以外は無効なハンドルを返す。
        /// 再生表は player を借りる。再生が終わっても、モードが EndPlayback を呼ぶまで player を破棄しないこと。
        [[nodiscard]] CutscenePlaybackHandle BeginPlayback(CutscenePlaybackHandle request, const Core::Identity& cutsceneId,
                                                           CutscenePlayer* player);
        /// 上に別のモードが積まれたら true を、元のモードに戻ったら false を渡す。
        /// 再開時に保留中の Skip を 1 回だけプレイヤーに渡す。すでに終了していれば何もしない。
        void SetModeSuspended(CutscenePlaybackHandle handle, bool bSuspended);
        /// 世代が一致する開始待ちまたは再生中の枠に終了を記録し、プレイヤーへの参照を外す。
        /// プレイヤーが終わった後でも記録できる。記録済みなら終了理由と終了順を変えない。
        void EndPlayback(CutscenePlaybackHandle handle, CutsceneEndReason reason);

        /// 枠が割り当て済みで、現在の世代と一致すれば、終了後も true を返す。
        [[nodiscard]] bool IsValid(CutscenePlaybackHandle handle) const;
        /// 世代が一致し、開始待ちか、再生中でプレイヤーがまだ終わっていなければ true を返す。
        [[nodiscard]] bool IsPlaying(CutscenePlaybackHandle handle) const;
        /// 世代が一致し、終了を記録済みか、プレイヤーがすでに終わっていれば true を返す。
        [[nodiscard]] bool IsFinished(CutscenePlaybackHandle handle) const;
        /// 世代が一致しない場合や、開始待ちまたは終了後の枠に対しては false を返す。
        /// モードの停止中は要求を再開まで保留し、受け付けたことを示す true を返す。
        /// それ以外は一時停止中でもプレイヤーの Skip をすぐに呼び、結果を返す。
        bool Skip(CutscenePlaybackHandle handle);
        /// 世代が一致し、終了していれば outReason に終了理由を書き込む。
        /// 記録前はプレイヤーの状態から理由を求め、記録後は保存した理由を返す。
        [[nodiscard]] bool TryGetEndReason(CutscenePlaybackHandle handle, CutsceneEndReason& outReason) const;

        /// 全枠の世代を進めてハンドルを無効にし、再生の記録とゲームモードの ID を消す。
        void Reset();

    private:
        struct PlaybackSlot
        {
            Core::Identity CutsceneId;
            CutscenePlayer* Player = nullptr;
            // 終了順を記録し、先に終了した枠から再利用する。
            uint64_t Order = 0;
            uint32_t Generation = 1;
            CutscenePlaybackState State = CutscenePlaybackState::Pending;
            CutsceneEndReason EndReason = CutsceneEndReason::Aborted;
            bool bModeSuspended = false;
            bool bSkipPending = false;
            bool bMarkedBeforeTransition = false;

            /// プレイヤーが終わっていれば、State に記録する前でも Ended を返す。
            [[nodiscard]] CutscenePlaybackState GetCurrentState() const;
        };

        [[nodiscard]] PlaybackSlot* FindPlayingSlot(CutscenePlaybackHandle handle);

        Core::GameMode::GameModeId m_GameModeId;
        Core::Container::FixedArray<PlaybackSlot, MaxSlots> m_Slots;
        /// 最後に確保した要求の枠番号と世代。遷移の途中ではこの要求がまだ開始待ちに見えるため、
        /// 待ち行列が空でも、次の再生を要求する直前の回収から除く。
        CutscenePlaybackHandle m_LatestRequest{};
        uint32_t m_UsedSlots = 0;
        uint64_t m_NextOrder = 0;
    };
} // namespace NorvesLib::Modules::Cinematic
