// Game が管理するカットシーンのアクター登録と通知の窓口を宣言する。
#pragma once

#include "CutsceneAnimation.h"
#include "CutsceneEnvironment.h"
#include "CutsceneVideo.h"
#include "Cinematic/ICutsceneHost.h"
#include "Core/Public/Container/Map.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Delegate/Delegate.h"
#include <cstdint>

#if NORVES_BUILD_DEVELOPMENT
#include "CutsceneSequenceDriver.h"
#endif

namespace NorvesLib::Core
{
    class Entity;
}

namespace Game::Cutscene
{
    /// 同じ Bridge を使うホスト間で、最初に借りる前の状態と返却時の指定をアクターごとに共有する。
    class CutsceneActorBorrows final
    {
    public:
        CutsceneActorBorrows() = default;
        CutsceneActorBorrows(const CutsceneActorBorrows&) = delete;
        CutsceneActorBorrows& operator=(const CutsceneActorBorrows&) = delete;

    private:
        friend class GameCutsceneHost;

        struct SavedVisibility
        {
            uint64_t ComponentId;
            bool bVisible;
        };

        struct State
        {
            uint32_t BorrowerCount = 0;
            uint64_t Serial = 0;
            NorvesLib::Modules::Cinematic::CutsceneActorState Saved;
            NorvesLib::Core::Container::VariableArray<SavedVisibility> SavedVisibilities;
            bool bRestoreTransformRequested = false;
            bool bRestoreVisibilityRequested = false;
            bool bRestoreBodyRequested = false;
            bool bHideRequested = false;

            void Capture(const NorvesLib::Core::Entity& entity);
            void RestoreVisibility(const NorvesLib::Core::Entity& entity) const;
            void ApplyReturn(NorvesLib::Core::Entity& entity) const;
        };

        [[nodiscard]] State* Find(uint64_t objectId, uint64_t serial);

        NorvesLib::Core::Container::Map<uint64_t, State> m_Entries;
        uint64_t m_LastSerial = 0;
    };

    /// カットシーンのアクターの論理名と、ゲーム側の受け手をまとめる。GameApplicationHandler が所有する。GameThread 専用。
    class GameCutsceneBridge
    {
    public:
        using EventHandler = NorvesLib::Core::Delegate<void, const NorvesLib::Modules::Cinematic::TimelineEvent&,
                                                       const NorvesLib::Modules::Cinematic::CutsceneDispatchContext&>;
        using EndHandler = NorvesLib::Core::Delegate<void, NorvesLib::Modules::Cinematic::CutsceneEndReason>;
        using PauseHandler = NorvesLib::Core::Delegate<void, bool>;

        /// 論理名に Entity の ObjectId を結ぶ。同じ名前は後勝ち。空の名前と 0 は拒否して false を返す。
        bool RegisterActor(const NorvesLib::Core::Container::String& logicalName, uint64_t objectId);
        /// 論理名の登録を外す。無ければ何もしない。
        void UnregisterActor(const NorvesLib::Core::Container::String& logicalName);
        /// 全部の登録を外す。
        void ClearActors();
        /// 論理名に結んだ ObjectId を返す。無ければ false を返す。
        [[nodiscard]] bool TryFindActor(const NorvesLib::Core::Container::String& logicalName, uint64_t& outObjectId) const;

        /// outNames を空にしてから、アクターの論理名を登録順に入れる。
        void CollectActorNames(NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& outNames) const;

        /// アクターの位置・表示・剛体の種別をホスト間で共有する借用表を返す。
        [[nodiscard]] CutsceneActorBorrows& GetActorBorrows();

        /// ホストが終了するまで GameApplicationHandler が保持するアニメーションの借用表を返す。
        [[nodiscard]] CutsceneAnimationBorrows& GetAnimationBorrows();

        /// 環境の上書きに使う識別子をホスト間で管理する表を返す。
        [[nodiscard]] CutsceneEnvironmentScopes& GetEnvironmentScopes();

        /// 動画の再生器を操作できるホストの判定に使う。
        [[nodiscard]] CutsceneVideoOwnership& GetVideoOwnership();

        /// event の受け手を差し替える。未束縛の Delegate で解除する。
        void SetEventHandler(EventHandler handler);
        /// 終わりの理由の受け手を差し替える。未束縛の Delegate で解除する。
        void SetEndHandler(EndHandler handler);
        /// 一時停止（true）と再開（false）の受け手を差し替える。未束縛の Delegate で解除する。
        /// 演出が所有する再生中の音を止めたり、再開したりするために使う。
        void SetPauseHandler(PauseHandler handler);
        /// 受け手が束縛されていれば event を送る。
        void NotifyEvent(const NorvesLib::Modules::Cinematic::TimelineEvent& event,
                         const NorvesLib::Modules::Cinematic::CutsceneDispatchContext& context) const;
        /// 受け手が束縛されていれば終わりの理由を送る。
        void NotifyEnded(NorvesLib::Modules::Cinematic::CutsceneEndReason reason) const;
        /// 受け手が束縛されていれば一時停止または再開を送る。
        void NotifyPauseChanged(bool bPaused) const;

        /// 確かめ用に再生開始からスキップまでの実時間を秒で設定する。負の値（既定 -1）で無効にする。
        void SetSkipAtSeconds(double seconds);
        [[nodiscard]] double GetSkipAtSeconds() const;
        /// 経過時間が設定した秒以上なら true を返す。設定や経過時間が非有限なら false を返す。
        [[nodiscard]] bool ShouldSkip(double elapsedSeconds) const;

#if NORVES_BUILD_DEVELOPMENT
        /// 開発ビルドで連番を書き出すドライバーを返す。GameApplicationHandler が起動引数で設定する。
        [[nodiscard]] CutsceneSequenceDriver& GetSequenceDriver();
        [[nodiscard]] const CutsceneSequenceDriver& GetSequenceDriver() const;
#endif

    private:
        struct ActorRegistration
        {
            NorvesLib::Core::Container::String LogicalName;
            uint64_t ObjectId;
        };

        NorvesLib::Core::Container::VariableArray<ActorRegistration> m_Actors;
        CutsceneActorBorrows m_ActorBorrows;
        CutsceneAnimationBorrows m_AnimationBorrows;
        CutsceneEnvironmentScopes m_EnvironmentScopes;
        CutsceneVideoOwnership m_VideoOwnership;
        EventHandler m_EventHandler;
        EndHandler m_EndHandler;
        PauseHandler m_PauseHandler;
        double m_SkipAtSeconds = -1.0;
#if NORVES_BUILD_DEVELOPMENT
        CutsceneSequenceDriver m_SequenceDriver;
#endif
    };
} // namespace Game::Cutscene
