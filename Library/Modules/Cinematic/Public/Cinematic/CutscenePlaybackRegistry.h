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

    /// GameThread 専用。再生要求ごとに開始待ち、再生中、終了のいずれかを記録する。
    /// 終了後も枠を再利用するまでは IsFinished が true を返し、終了理由を取得できる。
    /// 枠の再利用または Reset で世代が変わると、古いハンドルに対して
    /// IsPlaying、IsFinished、Skip はすべて false を返す。
    class CutscenePlaybackRegistry
    {
    public:
        static constexpr uint32_t MaxSlots = 64;

        /// カットシーンの再生時に積むゲームモードの ID を記録する。
        void SetGameModeId(Core::GameMode::GameModeId id);
        /// 有効なゲームモードの ID があれば outId に書き込む。
        [[nodiscard]] bool TryGetGameModeId(Core::GameMode::GameModeId& outId) const;

        /// 再生要求を開始待ちにする。全枠が開始待ちか再生中なら警告し、無効なハンドルを返す。
        [[nodiscard]] CutscenePlaybackHandle Request(const Core::Identity& cutsceneId);
        /// 指定した要求が開始待ちなら Aborted で終える。
        void Cancel(CutscenePlaybackHandle handle);
        /// 指定した枠の世代と台本 ID が一致し、開始待ちなら再生中にして request を返す。それ以外は無効なハンドルを返す。
        /// player は借用する。破棄する前に EndPlayback または Reset を呼ぶこと。
        [[nodiscard]] CutscenePlaybackHandle BeginPlayback(CutscenePlaybackHandle request, const Core::Identity& cutsceneId,
                                                           CutscenePlayer* player);
        /// 上に別のモードが積まれたら true を、元のモードに戻ったら false を渡す。
        /// 再開時に保留中の Skip を 1 回だけプレイヤーに渡す。
        void SetModeSuspended(CutscenePlaybackHandle handle, bool bSuspended);
        /// Enter の失敗時や Leave で開始待ちまたは再生中の要求を終え、プレイヤーへの参照を外す。
        void EndPlayback(CutscenePlaybackHandle handle, CutsceneEndReason reason);

        /// 世代が一致し、開始待ちか再生中なら true を返す。
        [[nodiscard]] bool IsPlaying(CutscenePlaybackHandle handle) const;
        /// 世代が一致し、終了していれば true を返す。
        [[nodiscard]] bool IsFinished(CutscenePlaybackHandle handle) const;
        /// 枠番号と世代が一致する再生中のプレイヤーがなければ false を返す。
        /// モードの停止中は要求を再開まで保留し、受け付けたことを示す true を返す。
        /// それ以外は一時停止中でもプレイヤーの Skip をすぐに呼び、結果を返す。
        bool Skip(CutscenePlaybackHandle handle);
        /// 世代が一致し、終了していれば outReason に終了理由を書き込む。
        [[nodiscard]] bool TryGetEndReason(CutscenePlaybackHandle handle, CutsceneEndReason& outReason) const;

        /// 全枠の世代を進めて再生の記録とゲームモードの ID を消す。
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
        };

        [[nodiscard]] bool Matches(CutscenePlaybackHandle handle) const;
        [[nodiscard]] PlaybackSlot* FindPlayingSlot(CutscenePlaybackHandle handle);

        Core::GameMode::GameModeId m_GameModeId;
        Core::Container::FixedArray<PlaybackSlot, MaxSlots> m_Slots;
        uint32_t m_UsedSlots = 0;
        uint64_t m_NextOrder = 0;
    };
} // namespace NorvesLib::Modules::Cinematic
