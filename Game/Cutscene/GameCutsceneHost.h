// カットシーンの依頼を Game のアクター・カメラ・通知へ結ぶホストを宣言する。
#pragma once

#include "CutsceneAnimation.h"
#include "CutsceneAudio.h"
#include "CutsceneEnemyPause.h"
#include "CutsceneEnvironment.h"
#include "CutscenePost.h"
#include "CutsceneStateEvent.h"
#include "CutsceneVideo.h"
#include "Cinematic/ICutsceneHost.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class Entity;
    class World;

    namespace Engine
    {
        class Engine;
    }

    namespace GameMode
    {
        struct GameModeContext;
        class GameModeScope;
    }
}

namespace Game::Cutscene
{
    class GameCutsceneBridge;

    /// CutsceneMode の Enter で作られ、プレイヤーより後に壊れる。GameThread 専用。
    class GameCutsceneHost final : public NorvesLib::Modules::Cinematic::ICutsceneHost
    {
    public:
        /// bridge と ctx が参照する段（ScopeRef）はホストより長く生きること。
        GameCutsceneHost(GameCutsceneBridge& bridge, NorvesLib::Core::GameMode::GameModeContext& ctx);
        ~GameCutsceneHost() override;

        void RequestAssets(const NorvesLib::Modules::Cinematic::TimelineRequires& requirements) override;
        void PrepareVideo(const NorvesLib::Modules::Cinematic::TimelineVideoClip& clip) override;
        [[nodiscard]] NorvesLib::Modules::Cinematic::CutsceneAssetLoadState GetAssetLoadState() const override;
        [[nodiscard]] NorvesLib::Modules::Cinematic::CutsceneActorHandle ResolveActor(
            const NorvesLib::Modules::Cinematic::TimelineActor& actor) override;
        [[nodiscard]] bool IsActorAlive(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor) const override;
        [[nodiscard]] uint32_t GetActorDepth(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor) const override;
        bool CaptureActorState(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor,
                               NorvesLib::Modules::Cinematic::CutsceneActorState& outState) override;
        void SetActorBodyType(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor,
                              NorvesLib::Modules::Cinematic::CutsceneBodyType bodyType) override;
        void ApplyActorFrame(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor,
                             const NorvesLib::Modules::Cinematic::EvaluatedActor& frame) override;
        void OnActorFramesWritten() override;
        void RestoreActorState(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor,
                               const NorvesLib::Modules::Cinematic::CutsceneActorState& state,
                               NorvesLib::Modules::Cinematic::CutsceneRestoreMask mask) override;
        void HideActor(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor) override;
        void DestroyActor(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor) override;

        [[nodiscard]] NorvesLib::Core::Rendering::CameraProxy GetCurrentCamera() const override;
        NorvesLib::Modules::Cinematic::ShotHandle PushShot(
            const NorvesLib::Modules::Cinematic::CameraShotState& state,
            const NorvesLib::Modules::Cinematic::BlendSpec& blendIn) override;
        bool UpdateShot(NorvesLib::Modules::Cinematic::ShotHandle handle,
                        const NorvesLib::Modules::Cinematic::CameraShotState& state) override;
        bool ReleaseShot(NorvesLib::Modules::Cinematic::ShotHandle handle,
                         const NorvesLib::Modules::Cinematic::BlendSpec& blendOut) override;
        void Cut() override;
        void ResolveCameraActors(const NorvesLib::Modules::Cinematic::EvaluatedCamera& camera,
                                 NorvesLib::Modules::Cinematic::CutsceneActorHandle lookAtActor,
                                 NorvesLib::Modules::Cinematic::CutsceneActorHandle focusActor,
                                 NorvesLib::Modules::Cinematic::CameraShotState& inOutState) override;

        void DispatchEvent(const NorvesLib::Modules::Cinematic::TimelineEvent& event,
                           const NorvesLib::Modules::Cinematic::CutsceneDispatchContext& context) override;
        void ApplyEnv(const NorvesLib::Modules::Cinematic::EvaluatedEnv& env) override;
        void ApplyPost(const NorvesLib::Modules::Cinematic::Timeline& timeline,
                       const NorvesLib::Modules::Cinematic::EvaluatedPost& post) override;
        void ApplySubtitles(const NorvesLib::Modules::Cinematic::Timeline& timeline,
                            const NorvesLib::Core::Container::VariableArray<NorvesLib::Modules::Cinematic::EvaluatedSubtitle>& subtitles) override;
        void ApplyVideo(const NorvesLib::Modules::Cinematic::Timeline& timeline,
                        const NorvesLib::Modules::Cinematic::EvaluatedVideo& video) override;
        void PlayAudioCue(const NorvesLib::Modules::Cinematic::TimelineAudioCue& cue,
                          const NorvesLib::Modules::Cinematic::CutsceneDispatchContext& context) override;
        void ApplyLifecycle(NorvesLib::Modules::Cinematic::CutsceneActorHandle actor,
                            NorvesLib::Modules::Cinematic::TimelineLifecycleAction action,
                            const NorvesLib::Modules::Cinematic::CutsceneDispatchContext& context) override;
        void OnPlaybackPauseChanged(bool bPaused) override;
        void OnModeSuspendChanged(bool bSuspended) override;
        void OnCutsceneEnded(NorvesLib::Modules::Cinematic::CutsceneEndReason reason) override;
        [[nodiscard]] bool TryReadStateKey(const NorvesLib::Core::Container::String& key,
                                          NorvesLib::Core::Container::String& outValue) const override;
        [[nodiscard]] bool TryPreviewStateEvent(const NorvesLib::Modules::Cinematic::TimelineEvent& event,
                                               const NorvesLib::Modules::Cinematic::CutsceneStateLookup& readOverride,
                                               NorvesLib::Core::Container::String& outKey,
                                               NorvesLib::Core::Container::String& outValue) const override;

    private:
        struct ActorEntry
        {
            uint64_t ObjectId;
            NorvesLib::Core::Entity* CachedEntity;
            bool bSpawned;
            mutable NorvesLib::Core::EntityHandle Handle;
            bool bBorrowed = false;
            uint64_t BorrowSerial = 0;
            bool bReturnRequested = false;
        };

        [[nodiscard]] NorvesLib::Core::Entity* FindLiveActor(
            NorvesLib::Modules::Cinematic::CutsceneActorHandle actor) const;

        void ReleaseBorrowedActors();
        void ReleaseBorrowed(NorvesLib::Modules::Cinematic::CutsceneEndReason reason);

        GameCutsceneBridge& m_Bridge;
        NorvesLib::Core::World& m_World;
        NorvesLib::Core::Engine::Engine& m_Engine;
        NorvesLib::Core::GameMode::GameModeScope& m_Scope;
        NorvesLib::Core::Container::VariableArray<ActorEntry> m_Actors;
        CutsceneAnimation m_Animation;
        CutsceneEnvironment m_Environment;
        CutscenePost m_Post;
        CutsceneAudio m_Audio;
        CutsceneVideo m_Video;
        CutsceneStateEvent m_StateEvent;
        CutsceneEnemyPause m_EnemyPause;
        bool m_bBorrowedReleased = false;
        bool m_bWarnedAssets = false;
        bool m_bWarnedSubtitles = false;
        bool m_bWarnedLifecycle = false;
        bool m_bWarnedDestroyHostActor = false;
    };
} // namespace Game::Cutscene
