#pragma once

#include "IStateMachine.h"
#include "IGameModeController.h"
#include "GameModeRegistry.h"
#include "GameModeTransition.h"
#include "GameModeScope.h"
#include "IGameMode.h"
#include "ISubRoutine.h"
#include "Container/Deque.h"
#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core::GameMode
{

    /**
     * @brief ゲームモードステートマシン
     *
     * IStateMachine（更新・シャットダウン）と IGameModeController（遷移要求）を
     * 1 つに実装するモードドライバ。ゲームモードを「スタック」で保持し、
     * 遷移要求を FIFO の「キュー」に積んで次の Update 先頭でまとめて適用する。
     *
     * スタックモデル:
     * - スタック最上段（back()）がアクティブモードで、毎フレーム Tick される。
     * - Change はトップを Leave→pop して新モードを push する。
     *   新モードの生成か Enter に失敗したときは、下にモードが残っていれば Resume する。
     * - Push は現トップを Suspend してスタックへ残し、新モードを積む（深さ+1）。
     * - Pop はトップを Leave→pop し、下のモードがあれば Resume する（深さ-1）。
     * - ResetStack は全モードを上から Leave→pop し、新モードを 1 段積む。
     * - Quit はスタックに触れずアプリ終了を要求する。
     *
     * 所有権モデル:
     * - 各 StackEntry が IGameMode と GameModeScope を TUniquePtr で所有する。
     *   StackEntry 内では Mode を Scope より先に宣言し、破棄時にモードが先に
     *   壊れる（モードがスコープ資源を参照していても安全）。
     * - World / RenderResources 等のサブシステムは GEngine が所有（非所有参照のみ）。
     *
     * 再入不変条件: 各 Request* は m_PendingQueue へ push_back するのみで、
     * m_Stack を同期的に変更しない。よってコールバック（Enter/Leave/Suspend/
     * Resume）内で m_Stack がリサイズされることはなく、キューに積まれた要求は
     * 同一フレーム内のドレインで連鎖的に解決される。
     *
     * 寿命: Shutdown は冪等であり、デストラクタが安全網として再度呼ぶ。エンジンは
     * World/RHI を破棄する前に Shutdown を明示的に呼び、Leave がそれより先に走る
     * ことを保証する。
     */
    class GameModeStateMachine final : public IStateMachine, public IGameModeController
    {
    public:
        GameModeStateMachine() = default;
        ~GameModeStateMachine() override { Shutdown(); } // 冪等な安全網

        GameModeStateMachine(const GameModeStateMachine&) = delete;
        GameModeStateMachine& operator=(const GameModeStateMachine&) = delete;

        /**
         * @brief レジストリへの参照を返す（Creator 登録用）
         */
        GameModeRegistry& Registry() { return m_Registry; }

        /**
         * @brief 初期モードの遷移要求を積む
         *
         * 実際の遷移は次の Update 先頭で適用される。
         * @param initialMode 最初に入るゲームモード
         * @param params      生成パラメータ
         */
        void Start(GameModeId initialMode, GameModeParams params = {});

        /**
         * @brief 保留の遷移要求がキューに残っているかを返す
         *
         * Request* や Start で積まれ、次の Update 先頭でまとめて適用される要求が
         * 1 件でも残っていれば true。Update 先頭のドレインでキューが空になった後は false。
         */
        bool HasPendingTransitions() const { return !m_PendingQueue.empty(); }

        // ========== IStateMachine ==========
        void Update(float deltaTime) override;
        void Shutdown() override;
        float GetDeltaTime() const override { return m_DeltaTime; }

        // ========== IGameModeController ==========
        void RequestChange(GameModeId id, GameModeParams params = {}) override;
        void RequestPush(GameModeId id, GameModeParams params = {}) override;
        void RequestPop() override;
        void RequestReset(GameModeId id, GameModeParams params = {}) override;
        void RequestExitApplication(int exitCode = 0) override;
        void RequestPushSubRoutine(Container::TUniquePtr<ISubRoutine> sub) override;
        void RequestPopSubRoutine() override;

    private:
        /// スタック 1 段分のエントリ（モード本体・スコープ・併走サブルーチン）。
        struct StackEntry
        {
            Container::TUniquePtr<IGameMode>     Mode;   // Scope より先に宣言: 破棄時にモードが先に壊れる
            Container::TUniquePtr<GameModeScope> Scope;
            // この段に積まれた併走サブルーチン（登録順=末尾が最後に積んだもの）。
            // 寿命=この段の寿命。段が破棄される際、Mode の Leave より前に逆順で
            // Leave される（LeaveEntrySubRoutines を参照）。
            Container::VariableArray<Container::TUniquePtr<ISubRoutine>> SubRoutines;
        };

        /// 保留キューを FIFO で空になるまで適用する（Update 先頭から呼ばれる）。
        void DrainPendingQueue();
        /// 1 件の遷移要求をスタックへ適用する（種別ごとに分岐）。
        /// PushSubRoutine は req から所有権を move-out するため非 const 参照で受ける。
        void ApplyTransition(GameModeTransitionRequest& req);
        /// 段が破棄される直前に、その段の全サブルーチンを逆順で Leave する（Mode より先）。
        void LeaveEntrySubRoutines(StackEntry& entry);
        /// 呼び出しサイト用の GameModeContext を構築する（値返し・コピー省略）。
        GameModeContext MakeContext(GameModeScope& scope, float dt);

        GameModeRegistry                               m_Registry;
        Container::VariableArray<StackEntry>           m_Stack;        // top = back()
        Container::Deque<GameModeTransitionRequest>    m_PendingQueue; // FIFO; front = front()
        float                                               m_DeltaTime = 0.0f;
        bool                                                m_bShutdown = false;
    };

} // namespace NorvesLib::Core::GameMode
