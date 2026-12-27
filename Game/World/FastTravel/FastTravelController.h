/// 行き先を選択・確認し、暗転、読み込み、テレポート、描画待ち、時刻更新、明転の順に進める。
/// CharacterBodyComponent::Teleport は次の物理ステップで適用され、ワールドの停止中は反映されない。
/// そこで停止中にスナップロードを済ませてから、黒を保ったままポーズを外す。
/// 移動と時刻更新の後の描画が落ち着くまで黒を保ち、到着結果を確定する。
#pragma once

#include "FastTravelNode.h"
#include "ITeleportListener.h"
#include "Core/Public/Container/VariableArray.h"

namespace Game::FastTravel
{
    class FastTravelRegistry;
    class IFastTravelHost;
    class IFastTravelCondition;

    enum class EFastTravelState : uint8_t
    {
        Idle, Selecting, Confirming, FadingOut, Loading, Teleporting, Settling, TimeSkip, FadingIn
    };

    enum class EFastTravelOutcome : uint8_t
    {
        None,    ///< まだ旅行を終えていない。
        Arrived, ///< テレポートが適用された。
        Aborted  ///< テレポートの適用前に中断した。
    };

    struct FastTravelSettings
    {
        float FadeOutSeconds = 0.45f;
        float FadeInSeconds = 0.6f;
        float MinBlackSeconds = 0.6f; ///< 読み込み開始から明転開始までの最小保持時間。
        uint32_t SettleFrames = 8;    ///< 移動後と時刻更新後にそれぞれ待つ描画フレーム数。
        float TimeoutSeconds = 20.0f; ///< 真っ黒のまま待つ実時間の上限。
        Container::String AutosaveReason = "fast_travel"; ///< 到着時の保存理由。空なら既定のキーを使う。
    };

    struct FastTravelPermission
    {
        bool bAllowed = true;
        Container::String ReasonKey; ///< 禁止された理由の文字列キー。許可時は空。
    };

    struct FastTravelResult
    {
        EFastTravelOutcome Outcome = EFastTravelOutcome::None;
        Container::String NodeId;
        bool bTimedOut = false;
        uint64_t HoldFrames = 0;   ///< 移動の適用後、黒の間に描き終えたフレーム数。
        double BlackSeconds = 0.0; ///< 黒を保った実時間。
    };

    namespace FastTravelReasonKeys
    {
        inline constexpr const char* Busy = "fast_travel.blocked.busy";
        inline constexpr const char* UnknownNode = "fast_travel.blocked.unknown_node";
        inline constexpr const char* NotReached = "fast_travel.blocked.not_reached";
    }

    class FastTravelController
    {
    public:
        /// 本体より長く生きるホストとレジストリを借りる。
        FastTravelController(IFastTravelHost& host, const FastTravelRegistry& registry,
                             const FastTravelSettings& settings = {});
        /// 進行中の旅行を終了してポーズと暗転を解く。
        /// 通知の中で本体を破棄しないこと。
        ~FastTravelController();
        /// 進行中の旅行の複製を禁止する。
        FastTravelController(const FastTravelController&) = delete;
        /// 別の旅行からの代入を禁止する。
        FastTravelController& operator=(const FastTravelController&) = delete;
        /// 進行中の旅行の移動を禁止する。
        FastTravelController(FastTravelController&&) = delete;
        /// 別の旅行からの移動代入を禁止する。
        FastTravelController& operator=(FastTravelController&&) = delete;

        /// 待機状態でのみ次の旅行の設定を変更する。
        bool SetSettings(const FastTravelSettings& settings);
        /// 現在の設定を返す。
        const FastTravelSettings& GetSettings() const { return m_Settings; }
        /// 禁止条件を評価順の末尾に登録する。空と重複は拒否する。
        bool AddCondition(const IFastTravelCondition* pCondition);
        /// 指定した禁止条件の登録を外す。
        bool RemoveCondition(const IFastTravelCondition* pCondition);
        /// 通知先を借りる。事前通知を受けた通知先は、事後通知まで生かすこと。
        /// 通知の中で追加した相手には、次の旅行から通知する。
        bool AddTeleportListener(ITeleportListener* pListener);
        /// 以降の旅行の通知先から外す。既に送った事前通知には事後通知を届ける。
        /// 通知の中で外しても今回の通知先には残るため、事後通知が終わるまで生かすこと。
        bool RemoveTeleportListener(ITeleportListener* pListener);
        /// 旅行中か、最初に該当した条件の理由を返す。
        FastTravelPermission CanFastTravel() const;
        /// 旅行の可否に加えて行き先の登録と到達を確認する。
        FastTravelPermission CanFastTravelTo(const Container::String& nodeId) const;
        /// 待機中なら行き先の選択を開く。
        bool OpenSelection();
        /// 選択中に許可された行き先を選び、確認に進む。
        FastTravelPermission SelectDestination(const Container::String& nodeId);
        /// 確認中の行き先を再検査し、許可されたら暗転を始める。
        FastTravelPermission Confirm();
        /// 選択中または確認中の旅行を取り消す。
        bool Cancel();
        /// 実時間の秒数を加算し、次の状態まで進める。
        void Update(float realDeltaSeconds);
        /// 待ちを打ち切り、到着時の時刻更新と保存を呼ばずに待機状態へ戻す。
        /// 通知の中で呼ぶと、その通知を全員に届け終えてから終了する。
        void Shutdown();

        /// 現在の状態を返す。
        EFastTravelState GetState() const { return m_State; }
        /// 確認中または旅行中の行き先を返す。
        const Container::String& GetSelectedNodeId() const { return m_Event.NodeId; }
        /// 最後にホストへ渡した暗転の不透明度を返す。
        float GetFadeAlpha() const { return m_FadeAlpha; }
        /// 暗転開始から明転完了までの区間かを返す。
        bool IsTravelling() const { return m_State >= EFastTravelState::FadingOut; }
        /// この旅行がワールドのポーズを保持しているかを返す。
        bool IsPauseHeld() const { return m_bPauseHeld; }
        /// 最後に終了した旅行の結果を返す。
        const FastTravelResult& GetLastResult() const { return m_LastResult; }

    private:
        /// 不透明度を記録してホストへ渡す。
        void SetFadeAlpha(float alpha);
        /// この旅行が積んだポーズだけを一度外す。
        void ReleasePause();
        /// 事前通知を送り、テレポートを要求する。
        void BeginTeleport();
        /// 今回の通知先を確定して事前通知を送り、旅行を続けられるか返す。
        bool NotifyBeforeTeleport();
        /// 事前通知と同じ通知先に適用結果を一度だけ届け、旅行を続けられるか返す。
        bool NotifyAfterTeleport(bool bApplied);
        /// 通知中に保留した終了を実行したら false を返す。
        bool FinishNotification();
        /// 適用待ちのテレポートを一度だけ確定し、到着または中断を記録する。
        void ResolvePendingTeleport();
        /// 適用時点のフレーム数と到着を記録する。
        void RecordArrival();
        /// 現在の黒待ちを時間切れとして終了する。
        void HandleTimeout();
        /// 黒の保持を終えた時点の結果を記録する。
        void FinishBlack();
        /// ポーズと未完の通知を片付け、明転を始める。
        void BeginFadeIn();
        /// 選択した行き先を消して待機状態へ戻す。
        void EnterIdle();

        IFastTravelHost& m_Host;
        const FastTravelRegistry& m_Registry;
        FastTravelSettings m_Settings;
        Container::VariableArray<const IFastTravelCondition*> m_Conditions;
        Container::VariableArray<ITeleportListener*> m_Listeners;
        Container::VariableArray<ITeleportListener*> m_AwaitingAfter;
        EFastTravelState m_State = EFastTravelState::Idle;
        FastTravelTeleportEvent m_Event{};
        double m_AdvanceTimeMinutes = 0.0;
        bool m_bAutoSaveOnArrival = false;
        bool m_bPauseHeld = false;
        bool m_bNotifying = false;
        bool m_bShutdownPending = false;
        bool m_bShuttingDown = false;
        float m_FadeAlpha = 0.0f;
        double m_FadeElapsed = 0.0;
        uint64_t m_AppliedFrame = 0;
        uint64_t m_TimeSkipFrame = 0;
        FastTravelResult m_Result;
        FastTravelResult m_LastResult;
    };
}
