// カットシーンがゲームスレッドで借りたアクターと、その返却に必要な状態を管理する。
#pragma once

#include "Cinematic/ICutsceneHost.h"

namespace NorvesLib::Modules::Cinematic
{
    /// アクターの借用と返却をタイムラインの登録順に管理する。GameThread 専用。
    class ActorBinding
    {
    public:
        ActorBinding() = default;
        ActorBinding(const ActorBinding&) = delete;
        ActorBinding& operator=(const ActorBinding&) = delete;

        /// Preparing で論理名を解決する。前回の借用分は呼び出し側で先に ReturnAll すること。
        void Resolve(ICutsceneHost& host, const Timeline& timeline);
        /// 開始前の状態を保存できたアクターを借り、物理ボディがあれば Kinematic にする。
        /// 同じハンドルに解決された名前は先に登録された名前の借用を共有し、通常終了・スキップ時は先の名前の onEnd で一度だけ返却する。
        void BorrowAll(ICutsceneHost& host);
        /// Tick の先頭で借用中のアクターの生存を確認し、失ったアクターを以後の操作から外す。
        void ValidateLiveness(ICutsceneHost& host);
        /// 借用を続けたまま、借用中のアクターの位置・回転・表示を借用前の値へ戻す。物理ボディの種類は戻さない。
        void RestoreBorrowed(ICutsceneHost& host);
        /// 終了理由に応じてアクターを返す。返却後に再度呼んでも何もしない。
        void ReturnAll(ICutsceneHost& host, CutsceneEndReason reason);
        /// 指定の添字で借用中のハンドルを返す。使用できない場合は無効なハンドルを返す。
        [[nodiscard]] CutsceneActorHandle GetUsableHandle(int32_t actorIndex) const;
        /// 解決に失敗した項目も含めた登録数を返す。
        [[nodiscard]] size_t GetActorCount() const;
        /// 借用中で、まだ失っていないアクターがいるかを返す。
        [[nodiscard]] bool HasBorrowedActors() const;
        /// ホストを呼ばずに登録を消す。返却後の片付けに使う。
        void Reset();

    private:
        struct Entry
        {
            CutsceneActorHandle Handle;
            TimelineActorSource Source = TimelineActorSource::Host;
            TimelineActorOnEnd OnEnd = TimelineActorOnEnd::Restore;
            Container::String Name;
            CutsceneActorState Saved;
            int32_t OwnerIndex = -1;
            bool bBorrowed = false;

            /// 生存を確認できなくなった借用は、ハンドルごと無効にする。
            bool CheckBorrowedActor(ICutsceneHost& host);
        };

        Container::VariableArray<Entry> m_Entries;
    };
} // namespace NorvesLib::Modules::Cinematic
