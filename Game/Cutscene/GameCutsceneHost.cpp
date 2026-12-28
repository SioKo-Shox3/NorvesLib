// カットシーンのアクター操作、カメラ制御、イベントと状態キーの橋渡しを実装する。
#include "GameCutsceneHost.h"

#include "CutsceneWorldActors.h"
#include "GameCutsceneBridge.h"
#include "Cinematic/ICinematicModule.h"
#include "Core/Public/Component/BoardComponent.h"
#include "Core/Public/Component/MeshComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Module/ModuleRegistry.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Save/GameStateStore.h"
#include "Physics/RigidBodyComponent.h"

#include <cmath>

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;
    namespace Math = NorvesLib::Math;
    namespace Physics = NorvesLib::Modules::Physics;

    namespace
    {
        template <typename Visitor>
        bool VisitVisibilityComponents(const Entity& entity, Visitor visit)
        {
            for (auto* component : entity.GetComponents())
            {
                if (component->IsPendingDestroy())
                    continue;

                if (auto* mesh = CastTo<Component::MeshComponent>(component))
                {
                    if (visit(*mesh))
                        return true;
                }
                else if (auto* skinned = CastTo<Component::SkinnedMeshComponent>(component))
                {
                    if (visit(*skinned))
                        return true;
                }
                else if (auto* board = CastTo<Component::BoardComponent>(component))
                {
                    if (visit(*board))
                        return true;
                }
            }
            return false;
        }

        void SetVisibility(const Entity& entity, bool visible)
        {
            VisitVisibilityComponents(entity, [visible](auto& component)
            {
                component.SetVisible(visible);
                return false;
            });
        }

        void RestoreLocalTransform(Entity& entity, const CutsceneActorState& saved)
        {
            if (saved.bHasTransform)
            {
                entity.SetLocalPosition(saved.LocalPosition);
                entity.SetLocalRotation(saved.LocalRotation);
                entity.SetLocalScale(saved.LocalScale);
            }
        }

        CutsceneBodyType ReadBodyType(const Entity& entity)
        {
            if (const auto* body = entity.GetComponent<Physics::RigidBodyComponent>();
                body && !body->IsPendingDestroy())
            {
                switch (body->GetBodyType())
                {
                case Physics::EPhysicsBodyType::Static: return CutsceneBodyType::Static;
                case Physics::EPhysicsBodyType::Dynamic: return CutsceneBodyType::Dynamic;
                case Physics::EPhysicsBodyType::Kinematic: return CutsceneBodyType::Kinematic;
                }
            }
            return CutsceneBodyType::None;
        }

        void ApplyBodyType(const Entity& entity, CutsceneBodyType bodyType)
        {
            Physics::EPhysicsBodyType physicsType;
            switch (bodyType)
            {
            case CutsceneBodyType::Static: physicsType = Physics::EPhysicsBodyType::Static; break;
            case CutsceneBodyType::Dynamic: physicsType = Physics::EPhysicsBodyType::Dynamic; break;
            case CutsceneBodyType::Kinematic: physicsType = Physics::EPhysicsBodyType::Kinematic; break;
            case CutsceneBodyType::None: return;
            default: return;
            }

            if (auto* body = entity.GetComponent<Physics::RigidBodyComponent>(); body && !body->IsPendingDestroy())
            {
                const auto result = body->SetBodyType(physicsType);
                if (result != Physics::EPhysicsResult::Success)
                {
                    NORVES_LOG_WARNING("Cutscene",
                                       "CUTSCENE_HOST stage=body_type_failed object_id=%llu result=%u 剛体の種別を変更できませんでした。",
                                       static_cast<unsigned long long>(entity.GetObjectId()), static_cast<unsigned>(result));
                }
            }
        }

        CameraDirector* FindCameraDirector()
        {
            auto* cinematic = FindCinematicModule(Module::GetModuleRegistry());
            return cinematic ? &cinematic->GetCameraDirector() : nullptr;
        }

        Math::Transform ReadCurrentWorldTransform(const Entity& entity)
        {
            // アクターを書き換えた直後は、子のワールド変換のキャッシュが更新されていないことがある。
            const auto local = entity.GetLocalTransform();
            const auto* parent = entity.GetParentEntity();
            return parent ? ReadCurrentWorldTransform(*parent) * local : local;
        }

        void AimCamera(Rendering::CameraProxy& camera, const Math::Vector3& target)
        {
            const auto direction = target - Math::Vector3{camera.PositionX, camera.PositionY, camera.PositionZ};
            const double length = std::hypot(double(direction.x), double(direction.y), double(direction.z));
            if (!(length > 0.0) || !std::isfinite(length))
                return;

            const Math::Vector3 forward{static_cast<float>(direction.x / length),
                                        static_cast<float>(direction.y / length),
                                        static_cast<float>(direction.z / length)};
            auto side = Math::Vector3::Cross(Math::Vector3::Up, forward);
            constexpr float minSquared = Math::Constants::EPSILON * Math::Constants::EPSILON;
            if (side.LengthSquared() <= minSquared)
            {
                // 真上・真下では元の右軸を視線に垂直な面へ投影する。
                const Math::Vector3 previousRight{camera.RightX, camera.RightY, camera.RightZ};
                side = Math::Vector3::Cross(Math::Vector3::Cross(forward, previousRight), forward);
                if (side.LengthSquared() <= minSquared)
                    side = Math::Vector3::Cross(Math::Vector3::Cross(forward, Math::Vector3::Right), forward);
            }
            const auto right = side.Normalized();
            const auto up = Math::Vector3::Cross(forward, right);
            camera.ForwardX = forward.x;
            camera.ForwardY = forward.y;
            camera.ForwardZ = forward.z;
            camera.RightX = right.x;
            camera.RightY = right.y;
            camera.RightZ = right.z;
            camera.UpX = up.x;
            camera.UpY = up.y;
            camera.UpZ = up.z;
        }

        void WarnUnsupported(bool& warned, [[maybe_unused]] const char* kind)
        {
            if (!warned)
            {
                warned = true;
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=unsupported kind=%s 未対応のトラックを無視します。", kind);
            }
        }
    } // namespace

    GameCutsceneHost::GameCutsceneHost(GameCutsceneBridge& bridge, GameMode::GameModeContext& ctx)
        : m_Bridge(bridge), m_World(ctx.WorldRef), m_Engine(ctx.EngineRef), m_Scope(ctx.ScopeRef),
          m_Animation(bridge.GetAnimationBorrows()), m_Environment(m_Engine, bridge.GetEnvironmentScopes()),
          m_Video(bridge.GetVideoOwnership())
    {
    }

    GameCutsceneHost::~GameCutsceneHost()
    {
        ReleaseBorrowed(CutsceneEndReason::Aborted);
    }

    void GameCutsceneHost::RequestAssets(const TimelineRequires& requirements)
    {
        m_bBorrowedReleased = false;
        if (!m_bWarnedAssets && (!requirements.Models.empty() || !requirements.Clips.empty()))
        {
            m_bWarnedAssets = true;
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=assets アセットの事前読み込みは未対応です。");
        }
        m_Audio.CheckLongAudio(requirements);
        m_EnemyPause.Begin();
    }

    void GameCutsceneHost::PrepareVideo(const TimelineVideoClip& clip)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (m_Bridge.GetSequenceDriver().IsEnabled())
        {
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=video_sequence 連番の書き出しには動画が含まれません。");
            return;
        }
#endif
        m_Video.Prepare(clip);
    }

    CutsceneAssetLoadState GameCutsceneHost::GetAssetLoadState() const
    {
        return m_Video.GetAssetLoadState();
    }

    CutsceneActorHandle GameCutsceneHost::ResolveActor(const TimelineActor& actor)
    {
        if (actor.Source == TimelineActorSource::Spawn)
        {
            NORVES_LOG_WARNING("Cutscene",
                               "CUTSCENE_HOST stage=spawn asset=%s モデルの読み込みは未対応です。",
                               actor.Asset.c_str());
            if (auto* entity = m_Scope.SpawnObject<Entity>())
            {
                m_Actors.push_back({entity->GetObjectId(), entity, true, m_World.GetEntityHandle(*entity)});
                return {m_Actors.size()};
            }
            NORVES_LOG_WARNING("Cutscene",
                               "CUTSCENE_HOST stage=spawn_failed name=%s アクターを生成できませんでした。",
                               actor.Name.c_str());
            return {};
        }

        uint64_t objectId = 0;
        if (!m_Bridge.TryFindActor(actor.Name, objectId))
        {
            const auto* placed = FindPlacedActorByKey(m_World, actor.Name);
            if (!placed)
            {
                NORVES_LOG_WARNING("Cutscene",
                                   "CUTSCENE_HOST stage=resolve_failed name=%s 手動登録にも配置キーにも一致するアクターが見つかりません。",
                                   actor.Name.c_str());
                return {};
            }
            objectId = placed->GetObjectId();
        }
        auto* entity = m_World.FindEntityByObjectId(objectId);
        if (!entity || entity->IsPendingDestroy())
        {
            NORVES_LOG_WARNING("Cutscene",
                               "CUTSCENE_HOST stage=resolve_failed name=%s ワールドに生存するアクターが見つかりません。",
                               actor.Name.c_str());
            return {};
        }
        const auto handle = m_World.GetEntityHandle(*entity);
        for (size_t i = 0; i < m_Actors.size(); ++i)
        {
            const auto& entry = m_Actors[i];
            if (entry.ObjectId == objectId && entry.CachedEntity == entity &&
                (!entry.Handle.IsValid() || entry.Handle == handle))
            {
                entry.Handle = handle;
                return {i + 1};
            }
        }
        m_Actors.push_back({objectId, entity, false, handle});
        return {m_Actors.size()};
    }

    Entity* GameCutsceneHost::FindLiveActor(CutsceneActorHandle actor) const
    {
        if (!actor.IsValid() || actor.Value > m_Actors.size())
            return nullptr;

        const auto& entry = m_Actors[static_cast<size_t>(actor.Value - 1)];
        auto* entity = entry.Handle.IsValid() ? m_World.ResolveEntityHandle(entry.Handle) : nullptr;
        const bool bRefreshHandle = entity == nullptr;
        if (bRefreshHandle)
        {
            entity = m_World.FindEntityByObjectId(entry.ObjectId);
        }
        if (!entity || entity != entry.CachedEntity || entity->IsPendingDestroy())
        {
            // 借り手が残っていても、見失ったアクターの借用記録だけを破棄する。
            auto& borrows = m_Bridge.GetActorBorrows();
            if (entry.bBorrowed && borrows.Find(entry.ObjectId, entry.BorrowSerial))
            {
                borrows.m_Entries.erase(entry.ObjectId);
            }
            return nullptr;
        }

        if (bRefreshHandle)
        {
            // ECS の行を作り直した場合も、同じアクターから現在のハンドルを取る。
            entry.Handle = m_World.GetEntityHandle(*entity);
        }
        return entity;
    }

    bool GameCutsceneHost::IsActorAlive(CutsceneActorHandle actor) const
    {
        return FindLiveActor(actor) != nullptr;
    }

    uint32_t GameCutsceneHost::GetActorDepth(CutsceneActorHandle actor) const
    {
        const auto* entity = FindLiveActor(actor);
        uint32_t depth = 0;
        for (const auto* parent = entity ? entity->GetParentEntity() : nullptr;
             parent; parent = parent->GetParentEntity())
        {
            ++depth;
        }
        return depth;
    }

    void CutsceneActorBorrows::State::Capture(const Entity& entity)
    {
        const auto transform = entity.GetLocalTransform();
        Saved.bHasTransform = true;
        Saved.LocalPosition = transform.position;
        Saved.LocalRotation = transform.rotation;
        Saved.LocalScale = transform.scale;
        Saved.BodyType = ReadBodyType(entity);
        VisitVisibilityComponents(entity, [this](const auto& component)
        {
            // コンポーネントの有効状態とは独立した、SetVisible が書き換える値を保存する。
            const bool bVisible = component.getbVisible().Get();
            SavedVisibilities.push_back({component.GetComponentId(), bVisible});
            if (!Saved.bHasVisibility)
            {
                Saved.bHasVisibility = true;
                Saved.bVisible = bVisible;
            }
            return false;
        });
    }

    void CutsceneActorBorrows::State::RestoreVisibility(const Entity& entity) const
    {
        VisitVisibilityComponents(entity, [this](auto& component)
        {
            const auto componentId = component.GetComponentId();
            for (const SavedVisibility& saved : SavedVisibilities)
            {
                if (saved.ComponentId == componentId)
                {
                    component.SetVisible(saved.bVisible);
                    break;
                }
            }
            return false;
        });
    }

    void CutsceneActorBorrows::State::ApplyReturn(Entity& entity) const
    {
        if (bRestoreTransformRequested)
        {
            RestoreLocalTransform(entity, Saved);
        }
        if (bRestoreVisibilityRequested)
        {
            RestoreVisibility(entity);
        }
        else if (bHideRequested)
        {
            SetVisibility(entity, false);
        }
        if (bRestoreBodyRequested && Saved.BodyType != CutsceneBodyType::None)
        {
            ApplyBodyType(entity, Saved.BodyType);
        }
    }

    bool GameCutsceneHost::CaptureActorState(CutsceneActorHandle actor, CutsceneActorState& outState)
    {
        const auto* entity = FindLiveActor(actor);
        if (!entity)
        {
            return false;
        }

        auto& entry = m_Actors[static_cast<size_t>(actor.Value - 1)];
        auto& borrows = m_Bridge.GetActorBorrows();
        auto [it, bFirst] = borrows.m_Entries.try_emplace(entry.ObjectId);
        auto& borrow = it->second;
        if (bFirst)
        {
            borrow.Serial = ++borrows.m_LastSerial;
            borrow.Capture(*entity);
        }
        if (!entry.bBorrowed || entry.BorrowSerial != borrow.Serial)
        {
            ++borrow.BorrowerCount;
            entry.bBorrowed = true;
            entry.BorrowSerial = borrow.Serial;
            entry.bReturnRequested = false;
        }
        outState = borrow.Saved;
        return true;
    }

    void GameCutsceneHost::SetActorBodyType(CutsceneActorHandle actor, CutsceneBodyType bodyType)
    {
        if (const auto* entity = FindLiveActor(actor))
            ApplyBodyType(*entity, bodyType);
    }

    void GameCutsceneHost::ApplyActorFrame(CutsceneActorHandle actor, const EvaluatedActor& frame)
    {
        auto* entity = FindLiveActor(actor);
        if (!entity)
            return;

        if (frame.bHasPosition)
        {
            if (frame.PositionSpace == TimelineSpace::World)
                entity->SetPosition(frame.Position);
            else
                entity->SetLocalPosition(frame.Position);
        }
        if (frame.bHasRotation)
        {
            if (frame.RotationSpace == TimelineSpace::World)
                entity->SetRotation(frame.Rotation);
            else
                entity->SetLocalRotation(frame.Rotation);
        }
        if (frame.bHasVisibility)
            SetVisibility(*entity, frame.bVisible);

        m_Animation.Apply(actor.Value, *entity, frame);
    }

    void GameCutsceneHost::OnActorFramesWritten()
    {
        m_Animation.ReleaseActorsWithoutAnimation([this](uint64_t key) { return FindLiveActor({key}); });
    }

    void GameCutsceneHost::RestoreActorState(CutsceneActorHandle actor, const CutsceneActorState& state, CutsceneRestoreMask mask)
    {
        auto* entity = FindLiveActor(actor);
        if (!entity)
        {
            return;
        }

        auto& entry = m_Actors[static_cast<size_t>(actor.Value - 1)];
        auto* borrow = m_Bridge.GetActorBorrows().Find(entry.ObjectId, entry.BorrowSerial);
        const bool bTransform = HasAnyRestoreBits(mask, CutsceneRestoreMask::Transform);
        const bool bVisibility = HasAnyRestoreBits(mask, CutsceneRestoreMask::Visibility);
        // 返却時のマスクだけが Body を含む。直後の HideActor も受けてから最後の借り手が反映する。
        if (HasAnyRestoreBits(mask, CutsceneRestoreMask::Body))
        {
            if (borrow)
            {
                borrow->bRestoreTransformRequested |= bTransform;
                borrow->bRestoreVisibilityRequested |= bVisibility;
                borrow->bRestoreBodyRequested = true;
            }
            entry.bReturnRequested = entry.bBorrowed;
        }
        else
        {
            // 再生中のタイムライン差し替えでは借用を続けたまま、次のフレームの前に戻す。
            if (bTransform)
            {
                RestoreLocalTransform(*entity, borrow ? borrow->Saved : state);
            }
            if (bVisibility)
            {
                if (borrow)
                {
                    borrow->RestoreVisibility(*entity);
                }
                else if (state.bHasVisibility)
                {
                    SetVisibility(*entity, state.bVisible);
                }
            }
        }
        if (HasAnyRestoreBits(mask, CutsceneRestoreMask::AnimationPlayback | CutsceneRestoreMask::AnimationTime))
        {
            m_Animation.Restore(actor.Value, entity, HasAnyRestoreBits(mask, CutsceneRestoreMask::AnimationTime));
        }
    }

    void GameCutsceneHost::HideActor(CutsceneActorHandle actor)
    {
        const auto* entity = FindLiveActor(actor);
        if (!entity)
        {
            return;
        }

        const auto& entry = m_Actors[static_cast<size_t>(actor.Value - 1)];
        if (entry.bReturnRequested)
        {
            if (auto* borrow = m_Bridge.GetActorBorrows().Find(entry.ObjectId, entry.BorrowSerial))
            {
                borrow->bHideRequested = true;
            }
            return;
        }
        SetVisibility(*entity, false);
    }

    void GameCutsceneHost::DestroyActor(CutsceneActorHandle actor)
    {
        auto* entity = FindLiveActor(actor);
        if (!entity)
        {
            return;
        }

        m_Animation.Restore(actor.Value, entity, false);
        auto& entry = m_Actors[static_cast<size_t>(actor.Value - 1)];
        if (entry.bBorrowed)
        {
            if (auto* borrow = m_Bridge.GetActorBorrows().Find(entry.ObjectId, entry.BorrowSerial))
            {
                borrow->bHideRequested = true;
                borrow->bRestoreBodyRequested |= !entry.bSpawned;
                entry.bReturnRequested = true;
            }
        }
        else
        {
            SetVisibility(*entity, false);
        }
        if (entry.bSpawned)
        {
            return;
        }
        if (!m_bWarnedDestroyHostActor)
        {
            m_bWarnedDestroyHostActor = true;
            NORVES_LOG_WARNING("Cutscene",
                               "CUTSCENE_HOST stage=unsupported kind=destroy_host_actor ゲーム側のアクターは持ち主の段が片付けるため、非表示にして残します。");
        }
    }

    Rendering::CameraProxy GameCutsceneHost::GetCurrentCamera() const
    {
        if (const auto* director = FindCameraDirector(); director && director->HasOutput())
            return director->GetLastOutput();

        return m_Engine.GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
    }

    ShotHandle GameCutsceneHost::PushShot(const CameraShotState& state, const BlendSpec& blendIn)
    {
        CameraShotState copy = state;
        m_Post.Decorate(copy);
        auto* director = FindCameraDirector();
        return director ? director->PushShot(copy, blendIn) : ShotHandle{};
    }

    bool GameCutsceneHost::UpdateShot(ShotHandle handle, const CameraShotState& state)
    {
        CameraShotState copy = state;
        m_Post.Decorate(copy);
        auto* director = FindCameraDirector();
        return director && director->UpdateShot(handle, copy);
    }

    bool GameCutsceneHost::ReleaseShot(ShotHandle handle, const BlendSpec& blendOut)
    {
        auto* director = FindCameraDirector();
        return director && director->ReleaseShot(handle, blendOut);
    }

    void GameCutsceneHost::Cut()
    {
        if (auto* director = FindCameraDirector())
            director->Cut();
    }

    void GameCutsceneHost::ResolveCameraActors(const EvaluatedCamera& camera, CutsceneActorHandle lookAtActor,
                                               CutsceneActorHandle focusActor, CameraShotState& inOutState)
    {
        if (camera.bLookAtPending)
        {
            if (const auto* entity = FindLiveActor(lookAtActor))
            {
                const auto world = ReadCurrentWorldTransform(*entity);
                AimCamera(inOutState.Camera, world.position + world.rotation * camera.LookAtOffset);
            }
        }
        if (const auto* entity = FindLiveActor(focusActor))
        {
            // Director が対象のワールド変換とローカルのオフセットからピントを求める。
            inOutState.Focus.TargetObjectId = entity->GetObjectId();
        }
    }

    void GameCutsceneHost::DispatchEvent(const TimelineEvent& event, const CutsceneDispatchContext& context)
    {
        m_StateEvent.TryApply(event, NorvesLib::Core::GEngine.GetGameStateStore());
        m_Bridge.NotifyEvent(event, context);
    }

    void GameCutsceneHost::ApplyEnv(const EvaluatedEnv& env)
    {
        m_Environment.Apply(env);
    }

    void GameCutsceneHost::ApplyPost(const Timeline& timeline, const EvaluatedPost& post)
    {
        m_Post.Update(timeline, post);
    }

    void GameCutsceneHost::ApplySubtitles(const Timeline&, const Container::VariableArray<EvaluatedSubtitle>& subtitles)
    {
        if (!subtitles.empty())
            WarnUnsupported(m_bWarnedSubtitles, "subtitle");
    }

    void GameCutsceneHost::ApplyVideo(const Timeline& timeline, const EvaluatedVideo& video)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (m_Bridge.GetSequenceDriver().IsEnabled())
            return;
#endif
        m_Video.Apply(timeline, video);
    }

    void GameCutsceneHost::PlayAudioCue(const TimelineAudioCue& cue, const CutsceneDispatchContext& context)
    {
        m_Audio.PlayCue(cue, context);
    }

    void GameCutsceneHost::ApplyLifecycle(CutsceneActorHandle, TimelineLifecycleAction, const CutsceneDispatchContext&)
    {
        WarnUnsupported(m_bWarnedLifecycle, "lifecycle");
    }

    void GameCutsceneHost::OnPlaybackPauseChanged(bool bPaused)
    {
        m_Video.SetPaused(bPaused);
        NORVES_LOG_INFO("Cutscene", "CUTSCENE_HOST stage=pause paused=%d", static_cast<int>(bPaused));
        m_Bridge.NotifyPauseChanged(bPaused);
    }

    void GameCutsceneHost::OnModeSuspendChanged(bool bSuspended)
    {
        m_Video.SetSuspended(bSuspended);
    }

    void GameCutsceneHost::OnCutsceneEnded(CutsceneEndReason reason)
    {
#if NORVES_BUILD_DEVELOPMENT
        const char* message = "連番の書き出しが完了する前にカットシーンの再生が終了しました（finished）。";
        if (reason == CutsceneEndReason::Skipped)
            message = "連番の書き出し中にカットシーンがスキップされました（skipped）。";
        else if (reason == CutsceneEndReason::Aborted)
            message = "連番の書き出し中にカットシーンの再生が中断されました（aborted）。";
        m_Bridge.GetSequenceDriver().Abort("playback_ended", message);
#endif
        ReleaseBorrowed(reason);
        m_Bridge.NotifyEnded(reason);
    }

    void GameCutsceneHost::ReleaseBorrowedActors()
    {
        auto& borrows = m_Bridge.GetActorBorrows();
        for (size_t i = 0; i < m_Actors.size(); ++i)
        {
            auto& entry = m_Actors[i];
            if (!entry.bBorrowed)
            {
                continue;
            }

            auto* entity = FindLiveActor({i + 1});
            auto* borrow = entity ? borrows.Find(entry.ObjectId, entry.BorrowSerial) : nullptr;
            if (borrow)
            {
                // 返却の前にホストが破棄された場合は、中断と同じく全項目を戻す。
                if (!entry.bReturnRequested)
                {
                    borrow->bRestoreTransformRequested = true;
                    borrow->bRestoreVisibilityRequested = true;
                    borrow->bRestoreBodyRequested = true;
                }

                if (--borrow->BorrowerCount == 0)
                {
                    borrow->ApplyReturn(*entity);
                    borrows.m_Entries.erase(entry.ObjectId);
                }
            }
            entry.bBorrowed = false;
            entry.BorrowSerial = 0;
            entry.bReturnRequested = false;
        }
    }

    void GameCutsceneHost::ReleaseBorrowed(CutsceneEndReason reason)
    {
        ReleaseBorrowedActors();
        if (m_bBorrowedReleased)
            return;
        m_bBorrowedReleased = true;

        // 返却前に消えたアクターも含め、残っているアニメーションの記録をすべて処理する。
        for (size_t i = 0; i < m_Actors.size(); ++i)
        {
            m_Animation.Restore(i + 1, FindLiveActor({i + 1}), false);
        }
        m_Animation.Reset();
        m_Environment.Clear();
        m_Post.Reset();
        m_Video.End();
        m_Audio.End(reason);
        m_EnemyPause.End();
        m_StateEvent.Reset();
    }

    bool GameCutsceneHost::TryReadStateKey(const Container::String& key, Container::String& outValue) const
    {
        return CutsceneStateEvent::TryReadFormatted(NorvesLib::Core::GEngine.GetGameStateStore(), Identity(key), outValue);
    }

    bool GameCutsceneHost::TryPreviewStateEvent(const TimelineEvent& event, const CutsceneStateLookup& readOverride,
                                                Container::String& outKey, Container::String& outValue) const
    {
        return m_StateEvent.TryPreview(event, NorvesLib::Core::GEngine.GetGameStateStore(), readOverride, outKey, outValue);
    }
} // namespace Game::Cutscene
