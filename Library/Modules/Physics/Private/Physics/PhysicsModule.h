#pragma once

#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Container/StringView.h"
#include "Container/UnorderedMap.h"
#include "Object/EntityHandle.h"
#include "Physics/CharacterMover.h"
#include "Physics/IPhysicsModule.h"
#include "Physics/PhysicsBroadphase.h"
#include "Physics/PhysicsTypes.h"
#include "Physics/StaticColliderPayloadHandler.h"
#include "Scene/SceneQuery.h"
#include "Thread/Thread.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::Physics
{
    class ColliderComponent;
    class CharacterBodyComponent;
    class RigidBodyComponent;
    class PhysicsModuleTestAccess;

    enum class EPhysicsDiagnostic : uint8_t
    {
        None,
        Duplicate,
    };

    class PhysicsModule final : public IPhysicsModule, private Core::Scene::IPhysicsSceneQueryProvider
    {
    public:
        PhysicsModule();
        ~PhysicsModule() override = default;

        Core::Identity GetModuleId() const override;
        const char* GetName() const override;

        bool Install(Core::Engine::Engine& engine) override;
        void RegisterReflectedTypes() override;
        void RegisterScriptBindings(Core::IScriptBindingRegistry& registry) override;
        bool Initialize() override;
        void Tick(float deltaTime) override;
        EPhysicsResult SetContactSolverSettings(const PhysicsContactSolverSettings& settings) override;
        PhysicsContactSolverSettings GetContactSolverSettings() const override;
        void StepPreFixed(float fixedDeltaTime) override;
        void StepFixed(float fixedDeltaTime) override;
        EPhysicsResult RegisterStaticColliderChunk(StaticColliderChunkKey key,
            Core::Container::Span<const StaticColliderDesc> colliders) override;
        EPhysicsResult UnregisterStaticColliderChunk(StaticColliderChunkKey key) override;
        void Shutdown() override;
        void Uninstall(Core::Engine::Engine& engine) override;

    private:
        class ScriptEventSource;
        void ReleaseScriptEventSources();

        struct ColliderSlot
        {
            bool bDetached = false;
            uint64_t ChunkKey = 0;
            ColliderComponent* Component = nullptr;
            Core::Entity* Owner = nullptr;
            uint32_t Generation = 1;
            bool bOccupied = false;
            bool bActive = false;
            bool bRetired = false;
        };

        struct StaticColliderChunk
        {
            Core::Container::VariableArray<uint32_t> SlotIndices;
            Core::Container::VariableArray<PhysicsShapeProxy> Proxies;
            // 全要素が名前なしなら空。それ以外は Proxies と同じ長さで、名前なしの要素には空文字列を置く。
            Core::Container::VariableArray<Core::Container::String> SurfaceNames;
        };

        struct PendingStaticColliderChunkOperation
        {
            uint64_t Key = 0;
            bool bRegister = false;
            StaticColliderChunk Chunk;
        };

        struct BodySlot
        {
            RigidBodyComponent* Component = nullptr;
            Core::Entity* Owner = nullptr;
            uint32_t Generation = 1;
            bool bOccupied = false;
            bool bActive = false;
            bool bRetired = false;
            Math::Vector3 PendingImpulse;
            Math::Vector3 PreStepPosition;
            Math::Vector3 IntegratedVelocity;
            Math::Vector3 PositionCorrection;
            bool bHadPreStepSnapshot = false;
        };

        struct SolverContact
        {
            Core::Scene::ColliderHandle First;
            Core::Scene::ColliderHandle Second;
            Math::GeometryContact Contact;
            // ResolveContacts の間だけ参照する。動かない側は nullptr。
            BodySlot* FirstBody = nullptr;
            BodySlot* SecondBody = nullptr;
            float FirstInverseMass = 0.0f;
            float SecondInverseMass = 0.0f;
            float Friction = 0.0f;
            float TargetNormalSpeed = 0.0f;
            Math::Vector3 StepSlide;
            float CarriedNormalImpulse = 0.0f;
            float NormalImpulse = 0.0f;
            Math::Vector3 TangentImpulse;
            float PositionImpulse = 0.0f;
            Math::Vector3 PositionTangentImpulse; // 接線方向の位置補正に使う積算値（力積 × 時間）。
            Core::Scene::SurfaceId FirstSurface{};
            Core::Scene::SurfaceId SecondSurface{};

            Math::Vector3 RelativeVelocity() const;
            void ApplyImpulse(const Math::Vector3& impulse) const;
            Math::Vector3 RelativePositionCorrection() const;
            void ApplyPositionImpulse(const Math::Vector3& impulse) const;
        };

        struct ContactImpulse
        {
            Core::Scene::ColliderHandle First;
            Core::Scene::ColliderHandle Second;
            Math::Vector3 Impulse; // Second が受ける力積をワールド座標で表す。
        };

        struct TriggerPairState
        {
            Core::Scene::ColliderHandle First;
            Core::Scene::ColliderHandle Second;
            Math::GeometryContact Contact;
            Core::Scene::SurfaceId FirstSurface{};
            Core::Scene::SurfaceId SecondSurface{};
        };

        enum class EPhysicsEventType : uint8_t
        {
            OverlapBegin,
            OverlapEnd,
            Hit,
        };

        struct PendingPhysicsEvent
        {
            EPhysicsEventType Type = EPhysicsEventType::OverlapBegin;
            Core::Scene::ColliderHandle First;
            Core::Scene::ColliderHandle Second;
            Math::GeometryContact Contact;
            float NormalImpulse = 0.0f;
            Core::Scene::SurfaceId FirstSurface{};
            Core::Scene::SurfaceId SecondSurface{};
        };

        friend class ColliderComponent;
        friend class CharacterBodyComponent;
        EPhysicsResult ValidateCharacterAccess(const CharacterBodyComponent& character) const;
        void RegisterCharacter(CharacterBodyComponent& character);
        void UnregisterCharacter(CharacterBodyComponent& character);
        // World の段に物理のシステムを登録する（同じ World へは 1 度だけ）。CharacterBody の可変の処理の登録もここ
        void RegisterWorldSystems(Core::World& world);
        // world に束ねられていて、初期化済みのときだけ自分を返す（段のシステムの呼び先の解決）
        static PhysicsModule* FindBoundModule(const Core::World& world);
        // 固定ステップの CharacterBody の要求（一覧の順 = 作成の順）。物理の一歩の前に段 FixedTick で呼ぶ。
        // collectionSerial は段が走っている収集の番号で、参加の番号がそれより後のものは呼ばない
        void RequestFixedCharacters(const Core::World& world, float fixedDeltaTime, uint64_t collectionSerial);
        void ProcessCharacterBodies(float dt, CharacterBodyComponent* onlyVariable = nullptr);
        void ProcessVariableCharacter(CharacterBodyComponent& character, float dt);
        void DispatchCharacterEvents();
        friend class RigidBodyComponent;
        friend class PhysicsModuleTestAccess;

        EPhysicsResult RegisterCollider(ColliderComponent& component);
        EPhysicsResult RegisterRigidBody(RigidBodyComponent& component);
        EPhysicsResult UnregisterCollider(ColliderComponent& component);
        EPhysicsResult UnregisterRigidBody(RigidBodyComponent& component);
        EPhysicsResult SetColliderSphere(ColliderComponent& component, float radius);
        EPhysicsResult SetColliderBox(ColliderComponent& component, const Math::Vector3& halfExtents);
        EPhysicsResult SetColliderCapsule(ColliderComponent& component, float radius, float halfHeight);
        EPhysicsResult SetColliderHeightField(ColliderComponent& component,
            Core::Container::TSharedPtr<const Core::Rendering::Terrain::TerrainHeightField> heightField);
        EPhysicsResult SetColliderConvex(ColliderComponent& component, Core::Container::TSharedPtr<const Math::ConvexHull> hull);
        EPhysicsResult SetColliderSurface(ColliderComponent& component, Core::Container::StringView name);
        void ResolveColliderSurface(ColliderComponent& component) const;
        void RefreshColliderSurfaces();
        EPhysicsResult SetColliderSurfaceId(ColliderComponent& component, uint8_t surfaceId);
        EPhysicsResult SetColliderLocalPose(ColliderComponent& component, const Math::Transform& localPose);
        EPhysicsResult SetColliderTrigger(ColliderComponent& component, bool bTrigger);
        EPhysicsResult SetColliderLayer(ColliderComponent& component, Core::Scene::PhysicsCollisionMask layer);
        EPhysicsResult SetColliderMask(ColliderComponent& component, Core::Scene::PhysicsCollisionMask mask);
        EPhysicsResult SetColliderUserData(ColliderComponent& component, uint64_t userData);
        EPhysicsResult SetBodyType(RigidBodyComponent& component, EPhysicsBodyType bodyType);
        EPhysicsResult SetBodyMass(RigidBodyComponent& component, float mass);
        EPhysicsResult SetBodyGravityScale(RigidBodyComponent& component, float gravityScale);
        EPhysicsResult SetBodyLinearVelocity(RigidBodyComponent& component, const Math::Vector3& velocity);
        EPhysicsResult AddBodyImpulse(RigidBodyComponent& component, const Math::Vector3& impulse);
        EPhysicsResult ValidateCollider(const ColliderComponent& component) const;
        EPhysicsResult GetOverlappingEntities(const ColliderComponent& component,
            Core::Container::VariableArray<Core::EntityHandle>& outEntities) const;
        EPhysicsResult ValidateRigidBody(const RigidBodyComponent& component) const;
        bool HasBodyStepStartPosition(const RigidBodyComponent& component) const;
        bool GetBodyColliderWorldSphere(const RigidBodyComponent& component, const Math::Transform& ownerTransform,
                                        Math::Vector3& outCenter, float& outRadius) const;
        uint32_t GetCallbackCount(const ColliderComponent& component) const;
        EPhysicsResult GetColliderRegistrationResult(const ColliderComponent& component) const;
        float GetColliderRadius(const ColliderComponent& component) const;
        void PrepareColliderGenerationWrap(ColliderComponent& component);
        void PrepareBodyGenerationWrap(RigidBodyComponent& component);
        void PrepareOverlapBeginGenerationWrap(ColliderComponent& component, PhysicsCallbackHandle& handle);
        bool IsBodyLifecycleActive(const BodySlot& body) const;
        bool IsColliderLifecycleActive(const ColliderSlot& collider) const;
        void DiscardBodyStepState(BodySlot& body);
        void ReconcileActiveStates();
        void UpdateRenderInterpolationDefault(BodySlot& body);
        void UpdateKinematicVelocities(float fixedDeltaTime);
        void IntegrateDynamics(float fixedDeltaTime);
        void ResolveContacts(float fixedDeltaTime);
        void CollectContacts(float fixedDeltaTime, const PhysicsContactSolverSettings& settings);
        void SolveContactVelocities(const PhysicsContactSolverSettings& settings);
        void SolveContactPositions(float fixedDeltaTime, const PhysicsContactSolverSettings& settings);
        void BuildEventQueue();
        void DispatchEvents();
        void PublishSnapshot();
        EPhysicsProxyMobility DetermineProxyMobility(const PhysicsShapeProxy& proxy) const;
        void BuildBroadphase(PhysicsBroadphase& outBroadphase, bool bRefreshLifecycle = false) const;
        bool IsStaticColliderChunkRegistered(uint64_t key) const;
        void SubmitStaticColliderChunkOperation(PendingStaticColliderChunkOperation& operation);
        void ResolveStaticChunkSurfaces(StaticColliderChunk& chunk) const;
        void ApplyStaticColliderChunkOperation(PendingStaticColliderChunkOperation& operation);
        void ApplyPendingStaticColliderChunkOperations();
        void RebuildPublishedSnapshot();
        void ResetTransientState();
        Math::Transform GetFreshWorldTransform(const Core::Entity& entity) const;
        Core::Scene::BodyHandle FindBodyHandle(const Core::Entity& owner, bool bRefreshLifecycle = false) const;
        ColliderSlot* FindColliderSlot(Core::Scene::ColliderHandle handle);
        const ColliderSlot* FindColliderSlot(Core::Scene::ColliderHandle handle) const;
        BodySlot* FindBodySlot(Core::Scene::BodyHandle handle);
        void MoveDynamicBody(BodySlot& body, const Math::Vector3& displacement);
        void ReleaseColliderSlot(uint32_t index);
        void ReleaseBodySlot(uint32_t index);

        Core::Scene::EPhysicsSceneQueryResult RefreshDynamicSnapshot() override;
        Core::Scene::EPhysicsSceneQueryResult ExecuteBatch(Core::Container::Span<const Core::Scene::PhysicsQueryDesc> queries,
            Core::Container::VariableArray<Core::Scene::PhysicsQueryHit>& outHits,
            Core::Container::VariableArray<Core::Scene::PhysicsQueryBatchResult>& outResults) const override;
        Core::Scene::EPhysicsSceneQueryResult ExecuteQuery(const Core::Scene::PhysicsQueryDesc& query,
            Core::Container::VariableArray<Core::Scene::PhysicsQueryHit>& outHits) const override;
        Core::Scene::EPhysicsSceneQueryResult Raycast(
            const Math::Ray& ray,
            float maxDistance,
            Core::Scene::PhysicsRaycastHit& outHit) const override;
        Core::Scene::EPhysicsSceneQueryResult OverlapSphere(
            const Math::Sphere& sphere,
            Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const override;
        Core::Scene::EPhysicsSceneQueryResult OverlapBox(
            const Math::OBB& box,
            Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const override;
        Core::Scene::EPhysicsSceneQueryResult OverlapCapsule(
            const Math::Capsule& capsule,
            Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const override;
        Core::Scene::EPhysicsSceneQueryResult GetColliderSurface(Core::Scene::ColliderHandle collider,
            Core::Scene::SurfaceId& outSurface) const override;
        Core::Scene::EPhysicsSceneQueryResult IsAlive(Core::Scene::ColliderHandle collider, bool& outAlive) const override;
        Core::Scene::EPhysicsSceneQueryResult IsAlive(Core::Scene::BodyHandle body, bool& outAlive) const override;
        Core::Scene::EPhysicsSceneQueryResult GetPublishedSnapshotSequence(uint64_t& outSequence) const override;

        bool IsOwnerThread() const;
        Core::Scene::EPhysicsSceneQueryResult GetReadinessResult() const;

        StaticColliderPayloadHandler m_StaticColliderPayloadHandler;
        ScatterColliderBinding m_ScatterColliderBinding;
        Core::Engine::Engine* m_Engine = nullptr;
        Thread::Thread::ThreadId m_OwnerThreadId;
        bool m_bBound = false;
        bool m_bInitialized = false;
        bool m_bFixedTickInProgress = false;
        // 要求を出している間の削除は null にしておき、走査の後で詰める
        bool m_bRequestingCharacters = false;
        // 参加の番号 = 登録したときの「次の収集」の番号（スケジューラの順序付きの呼び先と同じ規則）。
        // 収集の中で足したものは次の収集から固定の要求に加わる（旧の Tick の先頭の一覧と同じ）
        struct CharacterEntry
        {
            CharacterBodyComponent* Character = nullptr;
            uint64_t JoinSerial = 0;
        };
        Core::Container::VariableArray<CharacterEntry> m_Characters;
        bool m_bVariableCharacterInProgress = false;
        bool m_bCharacterInputInProgress = false;
        bool m_bHasPublishedSnapshot = false;
        uint64_t m_SurfaceRegistryRevision = 0;
        uint64_t m_PublishedSnapshotSequence = 0;
        Core::Container::VariableArray<ColliderSlot> m_ColliderSlots;
        Core::Container::UnorderedMap<ScriptEventSource*, Core::Container::TSharedPtr<ScriptEventSource>> m_ScriptEventSources;
        Core::Container::VariableArray<BodySlot> m_BodySlots;
        Core::Container::UnorderedMap<uint64_t, StaticColliderChunk> m_StaticColliderChunks;
        Core::Container::VariableArray<PendingStaticColliderChunkOperation> m_PendingStaticColliderChunkOperations;
        // 占有中のスロットだけを持つ。Owner ごとに高々 1 つ。
        Core::Container::UnorderedMap<const Core::Entity*, uint32_t> m_ColliderSlotByOwner;
        Core::Container::UnorderedMap<const Core::Entity*, uint32_t> m_BodySlotByOwner;
        Core::Container::VariableArray<PhysicsShapeProxy> m_CharacterQueryProxies;
        CharacterMoveScratch m_CharacterScratch;
        Core::Container::VariableArray<uint32_t> m_FreeColliderSlotIndices;
        Core::Container::VariableArray<uint32_t> m_FreeBodySlotIndices;
        EPhysicsDiagnostic m_LastDiagnostic = EPhysicsDiagnostic::None;
        uint32_t m_DuplicateDiagnosticCount = 0;
        uint32_t m_DispatchedEventCount = 0;
        uint32_t m_PendingEventCount = 0;
        Core::Container::VariableArray<TriggerPairState> m_PreviousTriggerPairs;
        Core::Container::VariableArray<TriggerPairState> m_CurrentTriggerPairs;
        Core::Container::VariableArray<PendingPhysicsEvent> m_PendingEvents;
        PhysicsContactSolverSettings m_ContactSolverSettings;
        Core::Container::VariableArray<SolverContact> m_SolverContacts;
        Core::Container::VariableArray<ContactImpulse> m_PreviousContactImpulses;
        PhysicsBroadphase m_WorkingBroadphase;
        PhysicsBroadphase m_PublishedBroadphase;
    };
} // namespace NorvesLib::Modules::Physics
