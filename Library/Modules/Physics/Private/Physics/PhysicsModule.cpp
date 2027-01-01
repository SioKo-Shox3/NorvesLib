#include "Physics/PhysicsModule.h"

#include "CoreTypes.h"
#include "Debug/DebugConfig.h"
#include "Ecs/EcsScheduler.h"
#include "Ecs/EcsTypes.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Math/ConvexGeometry.h"
#include "Math/VectorUtils.h"
#include "Object/Entity.h"
#include "Object/IUnknown.h"
#include "Object/World.h"
#include "Physics/CharacterBodyComponent.h"
#include "Physics/ColliderComponent.h"
#include "Physics/ColliderShapeTransform.h"
#include "Physics/PhysicsSurfaceName.h"
#include "Physics/RigidBodyComponent.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Debug/DebugVisFlags.h"
#include "Engine/NorvesEngine.h"
#include "Rendering/DebugDrawQueue.h"
#include "Rendering/RenderingCoordinator.h"
#include "Rendering/RenderWorld.h"
#endif
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Scene/SurfaceRegistry.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Scripting/ScriptEventBridge.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace NorvesLib::Modules::Physics
{
    namespace
    {
        constexpr const char* kPhysicsModuleName = "NorvesPhysicsModule";
        constexpr float kGravityAcceleration = 9.81f;

        Math::Vector3 ClampTangentImpulse(Math::Vector3 impulse, float limit)
        {
            const float length = impulse.Length();
            if (length > limit)
            {
                impulse *= limit / length;
            }
            return impulse;
        }

        bool IsFiniteVector(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool IsFiniteTransform(const Math::Transform& transform)
        {
            return IsFiniteVector(transform.position)
                && IsFiniteVector(transform.scale)
                && std::isfinite(transform.rotation.x)
                && std::isfinite(transform.rotation.y)
                && std::isfinite(transform.rotation.z)
                && std::isfinite(transform.rotation.w)
                && std::fabs(transform.scale.x) > 0.0f
                && std::fabs(transform.scale.y) > 0.0f
                && std::fabs(transform.scale.z) > 0.0f
                && Math::VectorUtils::LengthSquared(Math::Vector3(
                    transform.rotation.x,
                    transform.rotation.y,
                    transform.rotation.z))
                    + transform.rotation.w * transform.rotation.w > Math::Constants::EPSILON;
        }

        void WarnHeightFieldTransformRejected(const Core::Entity& entity)
        {
            static_cast<void>(entity);
            LOG_WARNING("PHYSICS_HEIGHTFIELD_TRANSFORM_REJECTED Entity world=%u slot=%u generation=%u: "
                        "回転・拡大または位置が高さ場に使えません",
                        entity.GetEntityHandle().WorldId, entity.GetEntityHandle().SlotIndex,
                        entity.GetEntityHandle().Generation);
        }

    } // namespace

    class PhysicsModule::ScriptEventSource final : public Core::IScriptEventSource
    {
    public:
        using RemoveCallback = EPhysicsResult (ColliderComponent::*)(PhysicsCallbackHandle);

        ScriptEventSource(PhysicsModule& module, Core::IScriptEventSink& sink, Core::Scene::ColliderHandle collider,
                          Core::EScriptEventKind kind, RemoveCallback remove)
            : m_Module(module), m_Sink(sink), m_Collider(collider), m_Kind(kind), m_RemoveCallback(remove)
        {
        }

        template <Core::EScriptEventKind Kind, auto Add, RemoveCallback Remove>
        static asQWORD Subscribe(const void* target, asIScriptFunction* callback)
        {
            Core::IScriptEventSink* sink = Core::IScriptEventSink::FromActiveScript();
            if (!sink || !callback)
            {
                return 0;
            }

            Core::Entity* entity = sink->ResolveEntityRef(target);
            Core::World* world = entity ? entity->GetWorld() : nullptr;
            PhysicsModule* module = world ? FindBoundModule(*world) : nullptr;
            if (!module || !module->IsOwnerThread())
            {
                return 0;
            }

            const auto it = module->m_ColliderSlotByOwner.find(entity);
            if (it == module->m_ColliderSlotByOwner.end())
            {
                return 0;
            }

            const ColliderSlot& slot = module->m_ColliderSlots[it->second];
            ColliderComponent* component = slot.Component;
            if (!component || component->IsPendingDestroy())
            {
                return 0;
            }

            const auto source = Core::Container::MakeShared<ScriptEventSource>(
                *module, *sink, Core::Scene::ColliderHandle{it->second, slot.Generation}, Kind, Remove);
            // 配送がコピーしたデリゲートからも、解除済みの源を呼ばない。
            const Core::Container::TWeakPtr<ScriptEventSource> weakSource = source;
            const Core::Delegate<void, const PhysicsContactEvent&> enqueue = [weakSource](const PhysicsContactEvent& event)
            {
                if (const auto active = weakSource.lock())
                {
                    active->Enqueue(event);
                }
            };
            module->m_ScriptEventSources.emplace(source.get(), source);
            try
            {
                if ((component->*Add)(enqueue, source->m_CallbackHandle) == EPhysicsResult::Success)
                {
                    source->m_SubscriptionId = sink->AddSubscription(callback, source.get());
                    if (source->m_SubscriptionId != 0)
                    {
                        return source->m_SubscriptionId;
                    }
                }
            }
            catch (...)
            {
                source->Disconnect();
                throw;
            }

            source->Disconnect();
            return 0;
        }

        void Unsubscribe()
        {
            if (!m_Sink.RemoveSubscription(m_SubscriptionId))
            {
                Disconnect();
            }
        }

        void OnScriptSubscriptionReleased(uint64_t /*subscriptionId*/) override
        {
            Disconnect();
        }

    private:
        void Enqueue(const PhysicsContactEvent& event)
        {
            if (m_SubscriptionId == 0)
            {
                return;
            }

            const ColliderSlot* self = m_Module.FindColliderSlot(event.Self);
            const ColliderSlot* other = m_Module.FindColliderSlot(event.Other);
            Core::ScriptEventPayload payload;
            payload.Kind = m_Kind;
            payload.Self = self ? self->Owner : nullptr;
            payload.Other = other ? other->Owner : nullptr;
            payload.Point = event.Contact.Point;
            payload.Normal = event.Contact.Normal;
            payload.Value = event.NormalImpulse;
            m_Sink.EnqueueEvent(m_SubscriptionId, payload);
        }

        void Disconnect()
        {
            m_SubscriptionId = 0;
            // 通知口を外し終わるまで、この源の所有権を保持する。
            const auto owner = m_Module.m_ScriptEventSources.extract(this);
            if (m_CallbackHandle.IsValid())
            {
                const ColliderSlot* slot = m_Module.FindColliderSlot(m_Collider);
                if (slot && slot->Component)
                {
                    (slot->Component->*m_RemoveCallback)(m_CallbackHandle);
                }
            }
        }

        PhysicsModule& m_Module;
        Core::IScriptEventSink& m_Sink;
        Core::Scene::ColliderHandle m_Collider;
        Core::EScriptEventKind m_Kind;
        RemoveCallback m_RemoveCallback;
        uint64_t m_SubscriptionId = 0;
        PhysicsCallbackHandle m_CallbackHandle;
    };

    PhysicsModule::PhysicsModule()
        : m_StaticColliderPayloadHandler(*this)
        , m_ScatterColliderBinding(*this)
        , m_OwnerThreadId(Thread::Thread::GetCurrentThreadId())
    {
    }

    Core::Identity PhysicsModule::GetModuleId() const
    {
        return Core::Identity(kPhysicsModuleName);
    }

    const char* PhysicsModule::GetName() const
    {
        return kPhysicsModuleName;
    }

    bool PhysicsModule::Install(Core::Engine::Engine& engine)
    {
        if (!IsOwnerThread())
        {
            return false;
        }

        if (m_bBound || m_Engine != nullptr)
        {
            return false;
        }

        if (engine.GetSceneQuery().BindPhysicsProvider(*this) != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return false;
        }

        m_Engine = &engine;
        m_bBound = true;
        m_StaticColliderPayloadHandler.SetScatterSystem(&engine.GetScatterSystem());
        m_ScatterColliderBinding.SetEngine(&engine);
        engine.GetScatterSystem().SetColliderListener(&m_ScatterColliderBinding);
        if (!engine.GetStreamingSystem().RegisterHandler(&m_StaticColliderPayloadHandler))
        {
            LOG_WARNING("PHYSICS_STREAMING_HANDLER_SKIPPED マニフェストが既にあるか、同じ種類のハンドラが登録済みです");
        }
        RegisterWorldSystems(engine.GetWorld());
        return true;
    }

    void PhysicsModule::RegisterWorldSystems(Core::World& world)
    {
        using namespace Core::Component;
        // CharacterBody の可変の処理は Movement と PoseFinalize の群（順・mask・優先度は Component の設定のまま）
        ComponentTickRegistration character;
        character.Name = "CharacterBody.MovementPoseFinalize";
        character.bPrimaryGroupOnly = false;
        character.Groups = TickGroupBit(ETickGroup::Movement) | TickGroupBit(ETickGroup::PoseFinalize);
        character.GroupRuns[static_cast<size_t>(ETickGroup::Movement)] = [](Component& component, float deltaTime)
        { static_cast<CharacterBodyComponent&>(component).TickMovementGroup(deltaTime); };
        character.GroupRuns[static_cast<size_t>(ETickGroup::PoseFinalize)] = [](Component& component, float deltaTime)
        { static_cast<CharacterBodyComponent&>(component).TickPoseFinalizeGroup(deltaTime); };
        character.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsWorldTransform>().Type);
        character.Writes.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsLocalTransform>().Type);
        world.RegisterComponentTick(CharacterBodyComponent::StaticClass(), character);

        // 固定ステップの段（設計 1.8）。World のシステムより後に登録するので、段の中では World の処理の後に走る:
        // FixedBegin: 姿勢の確定・補間の準備 → 物理の前の写し
        // FixedTick: CharacterBody の要求 → 物理の一歩（この段に先に登録したシステムは、その前に走る）
        // 段のスケジューラは World と同じ寿命で、システムを外す口が無い。呼び先は毎回モジュールの登録から引き直す
        Core::Ecs::SystemScheduler& scheduler = world.GetScheduler();
        const auto add = [&](const char* stageName, const char* name, Core::Ecs::EcsSystemFn fn)
        {
            if (scheduler.FindSystem(name) != Core::Ecs::kInvalidEcsSystem)
            {
                return;
            }
            Core::Ecs::SystemDesc desc;
            desc.Name = name;
            desc.Stage = scheduler.FindStage(stageName);
            desc.Thread = Core::ThreadPolicy::GameThreadOnly;
            desc.Run = fn;
            desc.User = &world;
            if (desc.Stage == Core::Ecs::kInvalidEcsStage || scheduler.RegisterSystem(desc) == Core::Ecs::kInvalidEcsSystem)
            {
                LOG_ERROR("PhysicsModule: 段 %s にシステム %s を登録できなかった", stageName, name);
            }
        };
        using Context = Core::Ecs::EcsSystemContext;
        add("FixedBegin", "Physics.FixedPre", [](void* user, const Context& context)
        {
            if (PhysicsModule* module = FindBoundModule(*static_cast<const Core::World*>(user)))
            {
                module->StepPreFixed(context.DeltaTime);
            }
        });
        add("FixedTick", "Physics.CharacterFixed", [](void* user, const Context& context)
        {
            const auto& owner = *static_cast<const Core::World*>(user);
            if (PhysicsModule* module = FindBoundModule(owner))
            {
                module->RequestFixedCharacters(owner, context.DeltaTime, context.CollectionSerial);
            }
        });
        add("FixedTick", "Physics.FixedStep", [](void* user, const Context& context)
        {
            if (PhysicsModule* module = FindBoundModule(*static_cast<const Core::World*>(user)))
            {
                module->StepFixed(context.DeltaTime);
            }
        });
    }

    PhysicsModule* PhysicsModule::FindBoundModule(const Core::World& world)
    {
        auto* module = dynamic_cast<PhysicsModule*>(FindPhysicsModule(Core::Module::GetModuleRegistry()));
        if (module == nullptr || !module->m_bBound || !module->m_bInitialized || module->m_Engine == nullptr ||
            &module->m_Engine->GetWorld() != &world)
        {
            return nullptr;
        }
        return module;
    }

    void PhysicsModule::RegisterReflectedTypes()
    {
        Core::ClassRegistry& classRegistry = Core::ClassRegistry::Get();
        const Core::IClass* colliderClass = ColliderComponent::StaticClass();
        const Core::IClass* rigidBodyClass = RigidBodyComponent::StaticClass();
        classRegistry.RegisterClass(colliderClass);
        classRegistry.RegisterClass(rigidBodyClass);
        classRegistry.RegisterClass(CharacterBodyComponent::StaticClass());
    }

    void PhysicsModule::RegisterScriptBindings(Core::IScriptBindingRegistry& registry)
    {
        using Kind = Core::EScriptEventKind;
        if (registry.SetDefaultNamespace("Physics"))
        {
            // AddSubscription が持つ参照とは別に、引数の参照は AngelScript が離す。
            registry.RegisterGlobalFunction("uint64 OnHit(const EntityRef &in target, EventCallback@+ callback)",
                asFUNCTION((ScriptEventSource::Subscribe<Kind::Hit, &ColliderComponent::AddOnHit,
                    &ColliderComponent::RemoveOnHit>)), asCALL_CDECL);
            registry.RegisterGlobalFunction("uint64 OnOverlapBegin(const EntityRef &in target, EventCallback@+ callback)",
                asFUNCTION((ScriptEventSource::Subscribe<Kind::OverlapBegin, &ColliderComponent::AddOnOverlapBegin,
                    &ColliderComponent::RemoveOnOverlapBegin>)), asCALL_CDECL);
            registry.RegisterGlobalFunction("uint64 OnOverlapEnd(const EntityRef &in target, EventCallback@+ callback)",
                asFUNCTION((ScriptEventSource::Subscribe<Kind::OverlapEnd, &ColliderComponent::AddOnOverlapEnd,
                    &ColliderComponent::RemoveOnOverlapEnd>)), asCALL_CDECL);
        }
        registry.SetDefaultNamespace("");
    }

    bool PhysicsModule::Initialize()
    {
        if (!IsOwnerThread() || !m_bBound || m_Engine == nullptr)
        {
            return false;
        }

        ResetTransientState();
        m_bInitialized = true;
        // 初期化前や再初期化前から常駐するチャンクを登録し直す。
        if (m_Engine->GetScatterSystem().GetColliderListener() == &m_ScatterColliderBinding)
        {
            m_Engine->GetScatterSystem().SetColliderListener(&m_ScatterColliderBinding);
        }
        for (auto& body : m_BodySlots)
            UpdateRenderInterpolationDefault(body);
        return true;
    }

#if NORVES_BUILD_DEVELOPMENT
    namespace
    {
        /// 物理の形のデバッグ描画の制限
        struct PhysicsDebugDrawLimits
        {
            float MaxDistanceMeters = 80.0f; ///< 主カメラから境界の箱までの距離がこれより遠い形は出さない
            uint32_t MaxShapes = 1024;       ///< 1 フレームに描く形の上限（近い順に残す）
        };

        /// 描く候補（形の添字と、間引きの中心から境界の箱までの距離の 2 乗）
        struct PhysicsDebugCandidate
        {
            uint32_t ProxyIndex = 0;
            float DistanceSquared = 0.0f;
            size_t VertexCount = 0;
        };

        /// 点から AABB の最も近い点までの距離の 2 乗（中なら 0）
        float DistanceSquaredToBounds(const Math::AABB& bounds, const Math::Vector3& point)
        {
            const float dx = std::max({bounds.Min.x - point.x, 0.0f, point.x - bounds.Max.x});
            const float dy = std::max({bounds.Min.y - point.y, 0.0f, point.y - bounds.Max.y});
            const float dz = std::max({bounds.Min.z - point.z, 0.0f, point.z - bounds.Max.z});
            return dx * dx + dy * dy + dz * dz;
        }

        double ProjectDebugVertex(const Math::Vector3& vertex, const Math::Vector3& axis)
        {
            return static_cast<double>(vertex.x) * axis.x + static_cast<double>(vertex.y) * axis.y
                + static_cast<double>(vertex.z) * axis.z;
        }

        // 頂点数の見積もりと描画で同じ面を使う。頂点と平面はともに凸包の中心からの相対座標。
        template <typename VisitFace>
        void ForEachConvexDebugFace(const Math::ConvexHull& hull, VisitFace visit)
        {
            const double tolerance = hull.GetMaxExtent() * 1e-4 + 1e-6;
            uint32_t indices[Math::ConvexHull::MaxVertexCount];
            for (uint32_t i = 0; i < hull.GetPlaneCount(); ++i)
            {
                const Math::Plane& plane = hull.GetPlane(i);
                uint32_t count = 0;
                for (uint32_t j = 0; j < hull.GetVertexCount(); ++j)
                {
                    const double distance = ProjectDebugVertex(hull.GetVertex(j), plane.Normal);
                    if (std::abs(distance - plane.Distance) <= tolerance)
                    {
                        indices[count++] = j;
                    }
                }
                if (count >= 3)
                {
                    visit(plane.Normal, indices, count);
                }
            }
        }

        void DrawConvexDebugShape(const Math::ConvexHull& hull, const Math::Vector4& color,
                                  Core::Rendering::DebugDrawQueue& queue)
        {
            using Math::Vector3;
            ForEachConvexDebugFace(hull, [&](const Vector3& normal, uint32_t* indices, uint32_t count)
            {
                // 法線と平行にならない軸から面内の直交軸を作り、面の頂点の平均を中心に角度順に並べる。
                const Vector3& axis = std::abs(normal.x) < 0.9f ? Vector3::UnitX : Vector3::UnitY;
                const Vector3 u = Vector3::Cross(normal, axis).Normalized();
                const Vector3 v = Vector3::Cross(normal, u);
                double centerU = 0.0;
                double centerV = 0.0;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const Vector3& vertex = hull.GetVertex(indices[i]);
                    centerU += ProjectDebugVertex(vertex, u);
                    centerV += ProjectDebugVertex(vertex, v);
                }
                centerU /= count;
                centerV /= count;
                double angles[Math::ConvexHull::MaxVertexCount];
                for (uint32_t i = 0; i < count; ++i)
                {
                    const Vector3& vertex = hull.GetVertex(indices[i]);
                    angles[indices[i]] = std::atan2(ProjectDebugVertex(vertex, v) - centerV,
                                                    ProjectDebugVertex(vertex, u) - centerU);
                }
                std::sort(indices, indices + count, [&](uint32_t a, uint32_t b)
                {
                    return angles[a] < angles[b];
                });

                Vector3 points[Math::ConvexHull::MaxVertexCount];
                for (uint32_t i = 0; i < count; ++i)
                {
                    points[i] = hull.GetCenter() + hull.GetVertex(indices[i]);
                }
                queue.AddPolyline(points, count, color, true);
            });
        }

        /// 形を描くのに積む頂点の数（カプセルは両端が重なると球で描くので、大きい方）
        size_t GetPhysicsDebugShapeVertexCount(const PhysicsShapeProxy& proxy)
        {
            using Core::Rendering::DebugDrawQueue;
            switch (proxy.Shape)
            {
            case EPhysicsProxyShape::Sphere:
                return DebugDrawQueue::GetSphereVertexCount();
            case EPhysicsProxyShape::Box:
                return DebugDrawQueue::GetBoxVertexCount();
            case EPhysicsProxyShape::Capsule:
                return std::max(DebugDrawQueue::GetCapsuleVertexCount(), DebugDrawQueue::GetSphereVertexCount());
            case EPhysicsProxyShape::Convex:
            {
                size_t vertexCount = 0;
                if (Core::Container::IsValid(proxy.Convex))
                {
                    ForEachConvexDebugFace(*proxy.Convex, [&](const Math::Vector3&, const uint32_t*, uint32_t count)
                    {
                        vertexCount += DebugDrawQueue::GetPolylineVertexCount(count, true);
                    });
                }
                return vertexCount;
            }
            default:
                return 0;
            }
        }

        /// 近い順に描き、描いた形の数を返す。DebugDrawQueue に入らなくなったらそこで止める
        uint32_t SubmitPhysicsDebugShapes(const Core::Container::VariableArray<PhysicsShapeProxy>& proxies,
                                          const Math::Vector3& cameraPosition, const PhysicsDebugDrawLimits& limits,
                                          Core::Rendering::DebugDrawQueue& queue)
        {
            if (limits.MaxShapes == 0 || !(limits.MaxDistanceMeters > 0.0f) || !IsFiniteVector(cameraPosition))
            {
                return 0;
            }

            // 球・箱・カプセル・凸包を候補にする（高さ場は描かない）
            const float maxDistanceSquared = limits.MaxDistanceMeters * limits.MaxDistanceMeters;
            Core::Container::VariableArray<PhysicsDebugCandidate> candidates;
            for (size_t proxyIndex = 0; proxyIndex < proxies.size(); ++proxyIndex)
            {
                const PhysicsShapeProxy& proxy = proxies[proxyIndex];
                const float distanceSquared = DistanceSquaredToBounds(proxy.Bounds, cameraPosition);
                if (!(distanceSquared <= maxDistanceSquared))
                {
                    continue;
                }
                const size_t vertexCount = GetPhysicsDebugShapeVertexCount(proxy);
                if (vertexCount != 0)
                {
                    candidates.push_back({static_cast<uint32_t>(proxyIndex), distanceSquared, vertexCount});
                }
            }

            const auto closer = [](const PhysicsDebugCandidate& lhs, const PhysicsDebugCandidate& rhs)
            {
                return lhs.DistanceSquared < rhs.DistanceSquared;
            };
            if (candidates.size() > limits.MaxShapes)
            {
                std::nth_element(candidates.begin(), candidates.begin() + limits.MaxShapes, candidates.end(), closer);
                candidates.resize(limits.MaxShapes);
            }
            std::sort(candidates.begin(), candidates.end(), closer);

            const Math::Vector4 triggerColor(0.2f, 0.9f, 1.0f, 1.0f);
            const Math::Vector4 staticColor(0.35f, 0.85f, 0.35f, 1.0f);
            const Math::Vector4 movingColor(1.0f, 0.6f, 0.1f, 1.0f);
            uint32_t submittedCount = 0;
            for (const PhysicsDebugCandidate& candidate : candidates)
            {
                const PhysicsShapeProxy& proxy = proxies[candidate.ProxyIndex];
                if (queue.GetVertexCount() + candidate.VertexCount > Core::Rendering::DebugDrawQueue::kMaxDebugLineVertices)
                {
                    // 線の列の上限。残りは遠い形なので、ここで止める
                    break;
                }

                const Math::Vector4& color = proxy.bTrigger ? triggerColor : (proxy.bStatic ? staticColor : movingColor);
                switch (proxy.Shape)
                {
                case EPhysicsProxyShape::Sphere:
                    queue.AddSphere(proxy.Sphere, color);
                    break;
                case EPhysicsProxyShape::Box:
                    queue.AddOBB(proxy.Box, color);
                    break;
                case EPhysicsProxyShape::Capsule:
                    queue.AddCapsule(proxy.Capsule, color);
                    break;
                case EPhysicsProxyShape::Convex:
                    DrawConvexDebugShape(*proxy.Convex, color, queue);
                    break;
                default:
                    break;
                }
                ++submittedCount;
            }
            return submittedCount;
        }
    } // namespace
#endif

    void PhysicsModule::Tick(float /*deltaTime*/)
    {
#if NORVES_BUILD_DEVELOPMENT
        // 物理の形はフレームに 1 回だけここで描く（FixedTick は 1 フレームに 0〜8 回走るので、そこで描くと重なる）
        if (!IsOwnerThread() || !m_bInitialized || m_Engine == nullptr)
        {
            return;
        }
        Core::Rendering::DebugDrawQueue& debugDraw = Core::GEngine.GetDebugDraw();
        if (!debugDraw.IsVisEnabled(::NorvesLib::Debug::VisFlag::Physics))
        {
            return;
        }

        // 間引きの中心は、デバッグのフリーカメラが置いた位置。無ければ主カメラの位置
        Math::Vector3 cullOrigin;
        if (!debugDraw.TryGetCullOrigin(cullOrigin))
        {
            const Core::Rendering::CameraProxy& camera =
                m_Engine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
            cullOrigin = Math::Vector3(camera.PositionX, camera.PositionY, camera.PositionZ);
        }
        (void)SubmitPhysicsDebugShapes(m_PublishedBroadphase.GetProxies(), cullOrigin, PhysicsDebugDrawLimits{}, debugDraw);
#endif
    }

    EPhysicsResult PhysicsModule::SetContactSolverSettings(const PhysicsContactSolverSettings& settings)
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        if (settings.IterationCount < 1 || settings.IterationCount > 64
            || !std::isfinite(settings.RestitutionMinimumSpeed) || settings.RestitutionMinimumSpeed < 0.0f
            || !std::isfinite(settings.AllowedPenetration) || settings.AllowedPenetration < 0.0f)
        {
            return EPhysicsResult::InvalidArgument;
        }

        m_ContactSolverSettings = settings;
        return EPhysicsResult::Success;
    }

    PhysicsContactSolverSettings PhysicsModule::GetContactSolverSettings() const
    {
        return IsOwnerThread() ? m_ContactSolverSettings : PhysicsContactSolverSettings{};
    }

    void PhysicsModule::StepPreFixed(float fixedDeltaTime)
    {
        if (!IsOwnerThread() || !m_bInitialized || !std::isfinite(fixedDeltaTime) || fixedDeltaTime <= 0.0f)
        {
            return;
        }

        if (m_bFixedTickInProgress || m_bVariableCharacterInProgress || m_bCharacterInputInProgress)
        {
            return;
        }
        ApplyPendingStaticColliderChunkOperations();
        for (BodySlot& body : m_BodySlots)
        {
            body.bHadPreStepSnapshot = false;
            if (!IsBodyLifecycleActive(body))
            {
                DiscardBodyStepState(body);
            }
            else if (body.bActive)
            {
                body.PreStepPosition = GetFreshWorldTransform(*body.Owner).position;
                body.bHadPreStepSnapshot = true;
            }
        }
    }

    void PhysicsModule::StepFixed(float fixedDeltaTime)
    {
        if (!IsOwnerThread() || !m_bInitialized || !std::isfinite(fixedDeltaTime) || fixedDeltaTime <= 0.0f)
        {
            return;
        }
        if (m_bFixedTickInProgress || m_bVariableCharacterInProgress || m_bCharacterInputInProgress)
        {
            return;
        }

        ApplyPendingStaticColliderChunkOperations();
        RefreshColliderSurfaces();

        struct StepGuard
        {
            bool& Active;
            explicit StepGuard(bool& active) : Active(active)
            {
                Active = true;
            }
            ~StepGuard()
            {
                Active = false;
            }
        } guard(m_bFixedTickInProgress);
        UpdateKinematicVelocities(fixedDeltaTime);
        ReconcileActiveStates();
        IntegrateDynamics(fixedDeltaTime);
        ProcessCharacterBodies(fixedDeltaTime);
        BuildBroadphase(m_WorkingBroadphase);
        ResolveContacts(fixedDeltaTime);
        BuildEventQueue();
        PublishSnapshot();
        m_bHasPublishedSnapshot = true;
        DispatchEvents();
        DispatchCharacterEvents();
    }

    void PhysicsModule::Shutdown()
    {
        if (!IsOwnerThread())
        {
            return;
        }

        m_bInitialized = false;
        ReleaseScriptEventSources();
        ResetTransientState();
    }

    void PhysicsModule::ReleaseScriptEventSources()
    {
        while (!m_ScriptEventSources.empty())
        {
            // Core の解除通知が同期で所有表から源を取り出す。
            const auto source = m_ScriptEventSources.begin()->second;
            source->Unsubscribe();
        }
    }

    void PhysicsModule::Uninstall(Core::Engine::Engine& engine)
    {
        if (!IsOwnerThread())
        {
            return;
        }

        if (!m_bBound)
        {
            m_ScatterColliderBinding.SetEngine(nullptr);
            m_Engine = nullptr;
            ResetTransientState();
            m_bInitialized = false;
            return;
        }

        if (m_Engine != &engine)
        {
            return;
        }

        const Core::Scene::EPhysicsSceneQueryResult result =
            engine.GetSceneQuery().UnbindPhysicsProvider(*this);
        if (result != Core::Scene::EPhysicsSceneQueryResult::Success
            && result != Core::Scene::EPhysicsSceneQueryResult::Unavailable)
        {
            return;
        }
        // Unavailable は provider が既に存在しないため dangling binding はない。

        engine.GetStreamingSystem().UnregisterHandler(&m_StaticColliderPayloadHandler);
        m_StaticColliderPayloadHandler.SetScatterSystem(nullptr);
        if (engine.GetScatterSystem().GetColliderListener() == &m_ScatterColliderBinding)
        {
            engine.GetScatterSystem().SetColliderListener(nullptr);
        }
        m_ScatterColliderBinding.SetEngine(nullptr);

        m_Engine = nullptr;
        m_bBound = false;
        ReleaseScriptEventSources();
        ResetTransientState();
        m_bInitialized = false;
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::RefreshDynamicSnapshot()
    {
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        if (m_bFixedTickInProgress)
        {
            return Core::Scene::EPhysicsSceneQueryResult::NotReady;
        }
        RefreshColliderSurfaces();
        RebuildPublishedSnapshot();
        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    void PhysicsModule::RebuildPublishedSnapshot()
    {
        PhysicsBroadphase candidate;
        candidate.ShareStaticTreeFrom(m_PublishedBroadphase);
        BuildBroadphase(candidate, true);
        // 確保と構築が完了してから問い合わせの公開値を交換する。
        static_assert(noexcept(m_PublishedBroadphase = std::move(candidate)));
        m_PublishedBroadphase = std::move(candidate);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::ExecuteBatch(Core::Container::Span<const Core::Scene::PhysicsQueryDesc> queries,
        Core::Container::VariableArray<Core::Scene::PhysicsQueryHit>& outHits,
        Core::Container::VariableArray<Core::Scene::PhysicsQueryBatchResult>& outResults) const
    {
        using Result = Core::Scene::EPhysicsSceneQueryResult;
        outHits.clear();
        outResults.clear();
        const auto readiness = GetReadinessResult();
        if (readiness != Result::Success)
        {
            return readiness;
        }
        if (queries.size() != 0 && queries.data() == nullptr)
        {
            return Result::InvalidArgument;
        }
        Core::Container::VariableArray<Core::Scene::PhysicsQueryHit> hits, itemHits;
        Core::Container::VariableArray<Core::Scene::PhysicsQueryBatchResult> results;
        results.reserve(queries.size());
        // 確保/評価が途中で失敗しても、呼出元へ部分結果を公開しない。
        for (size_t index = 0; index < queries.size(); ++index)
        {
            const auto& query = queries[index];
            const auto result = m_PublishedBroadphase.ExecuteQuery(query, itemHits);
            const size_t first = hits.size();
            const size_t count = result == Result::Success ? itemHits.size() : 0;
            if (count > hits.max_size() - first)
            {
                throw std::length_error("物理query batchのhit数が上限を超えました");
            }
            if (count != 0)
            {
                hits.insert(hits.end(), itemHits.begin(), itemHits.end());
            }
            results.push_back(Core::Scene::PhysicsQueryBatchResult{result, first, count});
        }
        static_assert(noexcept(outHits.swap(hits)) && noexcept(outResults.swap(results)));
        outHits.swap(hits);
        outResults.swap(results);
        return Result::Success;
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::ExecuteQuery(const Core::Scene::PhysicsQueryDesc& query,
        Core::Container::VariableArray<Core::Scene::PhysicsQueryHit>& outHits) const
    {
        outHits.clear();
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        return m_PublishedBroadphase.ExecuteQuery(query, outHits);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::Raycast(const Math::Ray& ray, float maxDistance,
        Core::Scene::PhysicsRaycastHit& outHit) const
    {
        outHit = {};
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        return m_PublishedBroadphase.RaycastQuery(ray,maxDistance,outHit);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::OverlapSphere(const Math::Sphere& sphere,
        Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const
    {
        outHits.clear();
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        Core::Scene::PhysicsQueryDesc query;
        query.Kind = Core::Scene::EPhysicsQueryKind::OverlapSphere;
        query.Sphere = sphere;
        return m_PublishedBroadphase.AppendOverlapQuery(query,outHits);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::OverlapBox(const Math::OBB& box,
        Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const
    {
        outHits.clear();
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        Core::Scene::PhysicsQueryDesc query;
        query.Kind = Core::Scene::EPhysicsQueryKind::OverlapBox;
        query.Box = box;
        return m_PublishedBroadphase.AppendOverlapQuery(query,outHits);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::OverlapCapsule(const Math::Capsule& capsule,
        Core::Container::VariableArray<Core::Scene::PhysicsOverlapHit>& outHits) const
    {
        outHits.clear();
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        Core::Scene::PhysicsQueryDesc query;
        query.Kind = Core::Scene::EPhysicsQueryKind::OverlapCapsule;
        query.Capsule = capsule;
        return m_PublishedBroadphase.AppendOverlapQuery(query,outHits);
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::GetColliderSurface(
        Core::Scene::ColliderHandle collider, Core::Scene::SurfaceId& outSurface) const
    {
        outSurface = Core::Scene::SurfaceId::Default();
        const auto readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        const PhysicsShapeProxy* proxy = m_PublishedBroadphase.FindProxy(collider);
        if (!proxy || !proxy->bHasSurface)
        {
            return Core::Scene::EPhysicsSceneQueryResult::NoHit;
        }
        outSurface = proxy->Surface;
        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::IsAlive(
        Core::Scene::ColliderHandle collider,
        bool& outAlive) const
    {
        outAlive = false;
        const Core::Scene::EPhysicsSceneQueryResult readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        outAlive = collider.IsValid() && collider.Index < m_ColliderSlots.size()
            && m_ColliderSlots[collider.Index].bOccupied
            && m_ColliderSlots[collider.Index].Generation == collider.Generation;
        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::IsAlive(
        Core::Scene::BodyHandle body,
        bool& outAlive) const
    {
        outAlive = false;
        const Core::Scene::EPhysicsSceneQueryResult readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }
        outAlive = body.IsValid() && body.Index < m_BodySlots.size()
            && m_BodySlots[body.Index].bOccupied
            && m_BodySlots[body.Index].Generation == body.Generation;
        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    bool PhysicsModule::IsStaticColliderChunkRegistered(uint64_t key) const
    {
        bool bRegistered = m_StaticColliderChunks.find(key) != m_StaticColliderChunks.end();
        for (const PendingStaticColliderChunkOperation& operation : m_PendingStaticColliderChunkOperations)
        {
            if (operation.Key == key)
            {
                bRegistered = operation.bRegister;
            }
        }
        return bRegistered;
    }

    EPhysicsResult PhysicsModule::RegisterStaticColliderChunk(StaticColliderChunkKey key,
        Core::Container::Span<const StaticColliderDesc> colliders)
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        if (!m_bInitialized)
        {
            return EPhysicsResult::InvalidState;
        }
        if (IsStaticColliderChunkRegistered(key.Value))
        {
            return EPhysicsResult::Duplicate;
        }
        if (colliders.size() != 0 && colliders.data() == nullptr)
        {
            return EPhysicsResult::InvalidArgument;
        }

        PendingStaticColliderChunkOperation operation;
        operation.Key = key.Value;
        operation.bRegister = true;
        operation.Chunk.Proxies.reserve(colliders.size());
        for (size_t index = 0; index < colliders.size(); ++index)
        {
            const StaticColliderDesc& desc = colliders[index];
            const bool hasSurfaceName = !desc.SurfaceName.empty();
            if (desc.bTrigger || (hasSurfaceName && !IsValidSurfaceName(desc.SurfaceName)) ||
                (!hasSurfaceName && desc.bHasSurface && m_Engine != nullptr &&
                    desc.Surface.Value >= m_Engine->GetSurfaceRegistry().GetSurfaceCount()))
            {
                return EPhysicsResult::InvalidArgument;
            }
            PhysicsShapeProxy proxy;
            EPhysicsProxyShape shape;
            switch (desc.Shape)
            {
            case EStaticColliderShape::Sphere:
                shape = EPhysicsProxyShape::Sphere;
                break;
            case EStaticColliderShape::Box:
                shape = EPhysicsProxyShape::Box;
                break;
            case EStaticColliderShape::Capsule:
                shape = EPhysicsProxyShape::Capsule;
                if (!std::isfinite(desc.CapsuleHalfHeight) || desc.CapsuleHalfHeight <= 0.0f)
                {
                    return EPhysicsResult::InvalidArgument;
                }
                break;
            case EStaticColliderShape::Convex:
                shape = EPhysicsProxyShape::Convex;
                if (!Core::Container::IsValid(desc.Convex) || !desc.Convex->IsValid()
                    || !BuildConvexWorldShape(desc.Convex, desc.WorldTransform, Math::Transform(), proxy))
                {
                    return EPhysicsResult::InvalidArgument;
                }
                break;
            default:
                return EPhysicsResult::InvalidArgument;
            }
            if ((shape == EPhysicsProxyShape::Sphere || shape == EPhysicsProxyShape::Capsule)
                && (!std::isfinite(desc.Radius) || desc.Radius <= 0.0f))
            {
                return EPhysicsResult::InvalidArgument;
            }
            if (shape == EPhysicsProxyShape::Box && (!IsFiniteVector(desc.HalfExtents)
                || desc.HalfExtents.x <= 0.0f || desc.HalfExtents.y <= 0.0f || desc.HalfExtents.z <= 0.0f))
            {
                return EPhysicsResult::InvalidArgument;
            }
            if (shape != EPhysicsProxyShape::Convex
                && !BuildColliderWorldShape(shape, desc.Radius, desc.CapsuleHalfHeight, desc.HalfExtents,
                    desc.WorldTransform, Math::Transform(), proxy))
            {
                return EPhysicsResult::InvalidArgument;
            }
            proxy.Body = Core::Scene::BodyHandle{};
            proxy.bHasEntity = false;
            proxy.Layer = desc.Layer;
            proxy.Mask = desc.Mask;
            proxy.UserData = desc.UserData;
            proxy.SurfaceId = desc.SurfaceId;
            if (hasSurfaceName)
            {
                auto& names = operation.Chunk.SurfaceNames;
                if (names.empty())
                {
                    names.resize(colliders.size());
                }
                names[index] = desc.SurfaceName;
                proxy.bHasSurface = true;
            }
            else
            {
                proxy.Surface = desc.bHasSurface ? desc.Surface : Core::Scene::SurfaceId::Default();
                proxy.bHasSurface = desc.bHasSurface;
            }
            proxy.bTrigger = false;
            proxy.Mobility = EPhysicsProxyMobility::Static;
            proxy.bStatic = true;
            proxy.bHasStaticChunk = true;
            proxy.StaticChunkKey = key.Value;
            operation.Chunk.Proxies.push_back(std::move(proxy));
        }
        SubmitStaticColliderChunkOperation(operation);
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::UnregisterStaticColliderChunk(StaticColliderChunkKey key)
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        if (!m_bInitialized)
        {
            return EPhysicsResult::InvalidState;
        }
        if (!IsStaticColliderChunkRegistered(key.Value))
        {
            return EPhysicsResult::NotRegistered;
        }
        PendingStaticColliderChunkOperation operation;
        operation.Key = key.Value;
        SubmitStaticColliderChunkOperation(operation);
        return EPhysicsResult::Success;
    }

    void PhysicsModule::SubmitStaticColliderChunkOperation(PendingStaticColliderChunkOperation& operation)
    {
        if (m_bFixedTickInProgress || m_bVariableCharacterInProgress || m_bCharacterInputInProgress)
        {
            m_PendingStaticColliderChunkOperations.push_back(std::move(operation));
            return;
        }

        // 同じ鍵の保留分は、後から来た即時操作で最終状態を置き換える。
        // 別の鍵の保留分は次のステップの入口まで反映しない。
        auto& pending = m_PendingStaticColliderChunkOperations;
        pending.erase(std::remove_if(pending.begin(), pending.end(), [&operation](const auto& previous)
        {
            return previous.Key == operation.Key;
        }), pending.end());
        if (m_StaticColliderChunks.find(operation.Key) != m_StaticColliderChunks.end())
        {
            PendingStaticColliderChunkOperation removal;
            removal.Key = operation.Key;
            ApplyStaticColliderChunkOperation(removal);
        }
        if (operation.bRegister)
        {
            ApplyStaticColliderChunkOperation(operation);
        }
        if (m_bHasPublishedSnapshot)
        {
            RebuildPublishedSnapshot();
        }
    }

    void PhysicsModule::ResolveStaticChunkSurfaces(StaticColliderChunk& chunk) const
    {
        for (size_t i = 0; i < chunk.SurfaceNames.size(); ++i)
        {
            const auto& name = chunk.SurfaceNames[i];
            if (!name.empty())
            {
                chunk.Proxies[i].Surface = m_Engine ? m_Engine->GetSurfaceRegistry().FindByName(name)
                    : Core::Scene::SurfaceId::Default();
            }
        }
    }

    void PhysicsModule::ApplyStaticColliderChunkOperation(PendingStaticColliderChunkOperation& operation)
    {
        if (!operation.bRegister)
        {
            const auto it = m_StaticColliderChunks.find(operation.Key);
            for (uint32_t index : it->second.SlotIndices)
            {
                ReleaseColliderSlot(index);
            }
            m_StaticColliderChunks.erase(it);
            return;
        }

        StaticColliderChunk& chunk = operation.Chunk;
        ResolveStaticChunkSurfaces(chunk);
        chunk.SlotIndices.reserve(chunk.Proxies.size());
        for (PhysicsShapeProxy& proxy : chunk.Proxies)
        {
            uint32_t index;
            if (!m_FreeColliderSlotIndices.empty())
            {
                index = m_FreeColliderSlotIndices.back();
                m_FreeColliderSlotIndices.pop_back();
            }
            else
            {
                index = static_cast<uint32_t>(m_ColliderSlots.size());
                m_ColliderSlots.emplace_back();
            }
            ColliderSlot& slot = m_ColliderSlots[index];
            slot.Component = nullptr;
            slot.Owner = nullptr;
            slot.bDetached = true;
            slot.ChunkKey = operation.Key;
            slot.bOccupied = true;
            slot.bActive = true;
            proxy.Collider = Core::Scene::ColliderHandle{index, slot.Generation};
            chunk.SlotIndices.push_back(index);
        }
        m_StaticColliderChunks.emplace(operation.Key, std::move(chunk));
    }

    void PhysicsModule::ApplyPendingStaticColliderChunkOperations()
    {
        if (m_PendingStaticColliderChunkOperations.empty())
        {
            return;
        }
        for (PendingStaticColliderChunkOperation& operation : m_PendingStaticColliderChunkOperations)
        {
            ApplyStaticColliderChunkOperation(operation);
        }
        m_PendingStaticColliderChunkOperations.clear();
        if (m_bHasPublishedSnapshot)
        {
            RebuildPublishedSnapshot();
        }
    }

    EPhysicsResult PhysicsModule::RegisterCollider(ColliderComponent& component)
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        if (component.m_ColliderHandle.IsValid())
        {
            const EPhysicsResult result = ValidateCollider(component);
            if (result == EPhysicsResult::Success)
            {
                ResolveColliderSurface(component);
            }
            return result;
        }

        Core::Entity* owner = component.GetOwner();
        if (!owner)
        {
            return EPhysicsResult::InvalidState;
        }
        if (m_ColliderSlotByOwner.find(owner) != m_ColliderSlotByOwner.end())
        {
            m_LastDiagnostic = EPhysicsDiagnostic::Duplicate;
            ++m_DuplicateDiagnosticCount;
            return EPhysicsResult::Duplicate;
        }

        uint32_t index = 0;
        if (!m_FreeColliderSlotIndices.empty())
        {
            index = m_FreeColliderSlotIndices.back();
            m_FreeColliderSlotIndices.pop_back();
        }
        else
        {
            index = static_cast<uint32_t>(m_ColliderSlots.size());
            m_ColliderSlots.emplace_back();
        }

        ColliderSlot& slot = m_ColliderSlots[index];
        slot.bDetached = false;
        slot.ChunkKey = 0;
        slot.Component = &component;
        slot.Owner = owner;
        slot.bOccupied = true;
        slot.bActive = false;
        m_ColliderSlotByOwner.emplace(owner, index);
        component.m_ColliderHandle = Core::Scene::ColliderHandle{index, slot.Generation};
        ResolveColliderSurface(component);
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::RegisterRigidBody(RigidBodyComponent& component)
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        if (component.m_BodyHandle.IsValid())
        {
            const auto result = ValidateRigidBody(component);
            if (result == EPhysicsResult::Success)
                if (auto* body = FindBodySlot(component.m_BodyHandle))
                    UpdateRenderInterpolationDefault(*body);
            return result;
        }

        Core::Entity* owner = component.GetOwner();
        if (!owner)
        {
            return EPhysicsResult::InvalidState;
        }
        if (m_BodySlotByOwner.find(owner) != m_BodySlotByOwner.end())
        {
            m_LastDiagnostic = EPhysicsDiagnostic::Duplicate;
            ++m_DuplicateDiagnosticCount;
            return EPhysicsResult::Duplicate;
        }

        uint32_t index = 0;
        if (!m_FreeBodySlotIndices.empty())
        {
            index = m_FreeBodySlotIndices.back();
            m_FreeBodySlotIndices.pop_back();
        }
        else
        {
            index = static_cast<uint32_t>(m_BodySlots.size());
            m_BodySlots.emplace_back();
        }

        BodySlot& slot = m_BodySlots[index];
        slot.Component = &component;
        slot.Owner = owner;
        slot.bOccupied = true;
        slot.bActive = false;
        m_BodySlotByOwner.emplace(owner, index);
        component.m_BodyHandle = Core::Scene::BodyHandle{index, slot.Generation};
        UpdateRenderInterpolationDefault(slot);
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::UnregisterCollider(ColliderComponent& component)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }

        ReleaseColliderSlot(component.m_ColliderHandle.Index);
        component.m_ColliderHandle = Core::Scene::ColliderHandle{};
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::UnregisterRigidBody(RigidBodyComponent& component)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }

        ReleaseBodySlot(component.m_BodyHandle.Index);
        component.m_BodyHandle = Core::Scene::BodyHandle{};
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderSphere(ColliderComponent& component, float radius)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(radius) || radius <= 0.0f)
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_Radius = radius;
        component.m_Convex = {};
        component.m_HeightField.reset();
        component.m_bHeightFieldTransformWarning = false;
        component.m_Shape = ColliderComponent::EColliderShape::Sphere;
        component.m_bHasShape = true;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderBox(ColliderComponent& component, const Math::Vector3& halfExtents)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(halfExtents.x) || !std::isfinite(halfExtents.y) || !std::isfinite(halfExtents.z)
            || halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f)
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_HalfExtents = halfExtents;
        component.m_Convex = {};
        component.m_HeightField.reset();
        component.m_bHeightFieldTransformWarning = false;
        component.m_Shape = ColliderComponent::EColliderShape::Box;
        component.m_bHasShape = true;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderCapsule(ColliderComponent& component, float radius, float halfHeight)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(radius) || !std::isfinite(halfHeight) || radius <= 0.0f || halfHeight < 0.0f)
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_Radius = radius;
        component.m_CapsuleHalfHeight = halfHeight;
        component.m_Convex = {};
        component.m_HeightField.reset();
        component.m_bHeightFieldTransformWarning = false;
        component.m_Shape = ColliderComponent::EColliderShape::Capsule;
        component.m_bHasShape = true;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderHeightField(ColliderComponent& component,
        Core::Container::TSharedPtr<const Core::Rendering::Terrain::TerrainHeightField> heightField)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }

        Math::AABB bounds;
        if (!Core::Container::IsValid(heightField) || !heightField->IsGrid() || !heightField->GetBounds(bounds))
        {
            return EPhysicsResult::InvalidArgument;
        }

        const ColliderSlot& slot = m_ColliderSlots[component.m_ColliderHandle.Index];
        PhysicsShapeProxy candidate;
        if (!BuildHeightFieldWorldShape(heightField, GetFreshWorldTransform(*slot.Owner), component.m_LocalPose, candidate))
        {
            WarnHeightFieldTransformRejected(*slot.Owner);
            return EPhysicsResult::InvalidArgument;
        }

        component.m_Convex = {};
        component.m_HeightField = std::move(heightField);
        component.m_Shape = ColliderComponent::EColliderShape::HeightField;
        component.m_bHasShape = true;
        component.m_bHeightFieldTransformWarning = false;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderConvex(ColliderComponent& component,
        Core::Container::TSharedPtr<const Math::ConvexHull> hull)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!Core::Container::IsValid(hull) || !hull->IsValid())
        {
            return EPhysicsResult::InvalidArgument;
        }

        if (component.m_Convex.Local != hull)
        {
            component.m_Convex = {};
            component.m_Convex.Local = std::move(hull);
        }
        component.m_HeightField.reset();
        component.m_bHeightFieldTransformWarning = false;
        component.m_Shape = ColliderComponent::EColliderShape::Convex;
        component.m_bHasShape = true;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderSurface(ColliderComponent& component, Core::Container::StringView name)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!name.empty() && !IsValidSurfaceName(name))
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.SurfaceName.Get() = Core::Container::String(name);
        ResolveColliderSurface(component);
        return EPhysicsResult::Success;
    }

    void PhysicsModule::ResolveColliderSurface(ColliderComponent& component) const
    {
        const auto& name = component.SurfaceName.Get();
        component.m_Surface = m_Engine && !name.empty()
            ? m_Engine->GetSurfaceRegistry().FindByName(name)
            : Core::Scene::SurfaceId::Default();
    }

    void PhysicsModule::RefreshColliderSurfaces()
    {
        if (!m_Engine)
        {
            return;
        }
        const uint64_t revision = m_Engine->GetSurfaceRegistry().GetRevision();
        if (revision == m_SurfaceRegistryRevision)
        {
            return;
        }
        for (const ColliderSlot& slot : m_ColliderSlots)
        {
            if (slot.bOccupied && !slot.bDetached && slot.Component)
            {
                ResolveColliderSurface(*slot.Component);
            }
        }
        for (auto& entry : m_StaticColliderChunks)
        {
            ResolveStaticChunkSurfaces(entry.second);
        }
        m_SurfaceRegistryRevision = revision;
    }

    EPhysicsResult PhysicsModule::SetColliderSurfaceId(ColliderComponent& component, uint8_t surfaceId)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        component.m_SurfaceId = surfaceId;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderLocalPose(ColliderComponent& component, const Math::Transform& localPose)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
            return result;
        Math::Transform prepared;
        if (!PrepareColliderLocalPose(localPose, prepared))
            return EPhysicsResult::InvalidArgument;
        const Math::Transform owner = GetFreshWorldTransform(*m_ColliderSlots[component.m_ColliderHandle.Index].Owner);
        if (!IsFiniteVector(owner.TransformPoint(prepared.position)))
            return EPhysicsResult::InvalidArgument;
        if (component.m_bHasShape)
        {
            EPhysicsProxyShape shape = EPhysicsProxyShape::Sphere;
            bool bPrimitiveShape = false;
            PhysicsShapeProxy candidate;
            switch (component.m_Shape)
            {
            case ColliderComponent::EColliderShape::Sphere:
                shape = EPhysicsProxyShape::Sphere;
                bPrimitiveShape = true;
                break;
            case ColliderComponent::EColliderShape::Box:
                shape = EPhysicsProxyShape::Box;
                bPrimitiveShape = true;
                break;
            case ColliderComponent::EColliderShape::Capsule:
                shape = EPhysicsProxyShape::Capsule;
                bPrimitiveShape = true;
                break;
            case ColliderComponent::EColliderShape::HeightField:
                if (!BuildHeightFieldWorldShape(component.m_HeightField, owner, prepared, candidate))
                {
                    return EPhysicsResult::InvalidArgument;
                }
                break;
            case ColliderComponent::EColliderShape::Convex:
                if (!BuildConvexWorldShape(component.m_Convex.Local, owner, prepared, candidate))
                {
                    return EPhysicsResult::InvalidArgument;
                }
                break;
            case ColliderComponent::EColliderShape::None:
            default:
                return EPhysicsResult::InvalidState;
            }
            if (bPrimitiveShape && !BuildColliderWorldShape(shape, component.m_Radius, component.m_CapsuleHalfHeight,
                                                            component.m_HalfExtents, owner, prepared, candidate))
            {
                return EPhysicsResult::InvalidArgument;
            }
        }
        component.m_LocalPose = prepared;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderTrigger(ColliderComponent& component, bool bTrigger)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }

        component.m_bTrigger = bTrigger;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderLayer(ColliderComponent& component, Core::Scene::PhysicsCollisionMask layer)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        component.m_CollisionLayer = layer;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderMask(ColliderComponent& component, Core::Scene::PhysicsCollisionMask mask)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        component.m_CollisionMask = mask;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetColliderUserData(ColliderComponent& component, uint64_t userData)
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        component.m_UserData = userData;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetBodyType(RigidBodyComponent& component, EPhysicsBodyType bodyType)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (bodyType != EPhysicsBodyType::Static && bodyType != EPhysicsBodyType::Dynamic
            && bodyType != EPhysicsBodyType::Kinematic)
        {
            return EPhysicsResult::InvalidArgument;
        }
        if (bodyType == EPhysicsBodyType::Dynamic && component.GetOwner()->GetParentEntity() != nullptr)
        {
            return EPhysicsResult::InvalidState;
        }

        component.m_BodyType = bodyType;
        if (bodyType != EPhysicsBodyType::Dynamic)
        {
            if (BodySlot* body = FindBodySlot(component.m_BodyHandle))
            {
                body->PendingImpulse = Math::Vector3();
            }
        }
        if (auto* body = FindBodySlot(component.m_BodyHandle))
            UpdateRenderInterpolationDefault(*body);
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetBodyMass(RigidBodyComponent& component, float mass)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(mass) || mass <= 0.0f)
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_Mass = mass;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetBodyGravityScale(RigidBodyComponent& component, float gravityScale)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(gravityScale))
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_GravityScale = gravityScale;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::SetBodyLinearVelocity(
        RigidBodyComponent& component,
        const Math::Vector3& velocity)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
        {
            return EPhysicsResult::InvalidArgument;
        }

        component.m_LinearVelocity = velocity;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::AddBodyImpulse(RigidBodyComponent& component, const Math::Vector3& impulse)
    {
        const EPhysicsResult result = ValidateRigidBody(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }
        if (!std::isfinite(impulse.x) || !std::isfinite(impulse.y) || !std::isfinite(impulse.z))
        {
            return EPhysicsResult::InvalidArgument;
        }

        BodySlot* body = FindBodySlot(component.m_BodyHandle);
        if (!body)
        {
            return EPhysicsResult::NotRegistered;
        }

        if (component.m_BodyType != EPhysicsBodyType::Dynamic)
        {
            return EPhysicsResult::InvalidState;
        }

        body->PendingImpulse += impulse;
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::ValidateCollider(const ColliderComponent& component) const
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        const Core::Scene::ColliderHandle handle = component.m_ColliderHandle;
        if (!handle.IsValid() || handle.Index >= m_ColliderSlots.size())
        {
            return EPhysicsResult::NotRegistered;
        }

        const ColliderSlot& slot = m_ColliderSlots[handle.Index];
        return slot.bOccupied && !slot.bDetached && slot.Generation == handle.Generation && slot.Component == &component
            ? EPhysicsResult::Success
            : EPhysicsResult::NotRegistered;
    }

    EPhysicsResult PhysicsModule::GetOverlappingEntities(const ColliderComponent& component,
        Core::Container::VariableArray<Core::EntityHandle>& outEntities) const
    {
        const EPhysicsResult result = ValidateCollider(component);
        if (result != EPhysicsResult::Success)
        {
            return result;
        }

        const auto self = component.m_ColliderHandle;
        for (const TriggerPairState& pair : m_PreviousTriggerPairs)
        {
            if (pair.First != self && pair.Second != self)
            {
                continue;
            }
            const ColliderSlot* other = FindColliderSlot(pair.First == self ? pair.Second : pair.First);
            if (!other || other->bDetached || !other->Owner)
            {
                continue;
            }
            const auto entity = other->Owner->GetEntityHandle();
            if (entity.IsValid())
            {
                outEntities.push_back(entity);
            }
        }
        return EPhysicsResult::Success;
    }

    EPhysicsResult PhysicsModule::ValidateRigidBody(const RigidBodyComponent& component) const
    {
        if (!IsOwnerThread())
        {
            return EPhysicsResult::WrongThread;
        }
        const Core::Scene::BodyHandle handle = component.m_BodyHandle;
        if (!handle.IsValid() || handle.Index >= m_BodySlots.size())
        {
            return EPhysicsResult::NotRegistered;
        }

        const BodySlot& slot = m_BodySlots[handle.Index];
        return slot.bOccupied && slot.Generation == handle.Generation && slot.Component == &component
            ? EPhysicsResult::Success
            : EPhysicsResult::NotRegistered;
    }

    bool PhysicsModule::HasBodyStepStartPosition(const RigidBodyComponent& component) const
    {
        return ValidateRigidBody(component) == EPhysicsResult::Success
            && m_BodySlots[component.m_BodyHandle.Index].bHadPreStepSnapshot;
    }

    bool PhysicsModule::GetBodyColliderWorldSphere(const RigidBodyComponent& component, const Math::Transform& ownerTransform,
                                                   Math::Vector3& outCenter, float& outRadius) const
    {
        if (ValidateRigidBody(component) != EPhysicsResult::Success)
        {
            return false;
        }
        const auto& body = m_BodySlots[component.m_BodyHandle.Index];
        const auto it = m_ColliderSlotByOwner.find(body.Owner);
        if (it == m_ColliderSlotByOwner.end())
        {
            return false;
        }
        const auto& slot = m_ColliderSlots[it->second];
        const auto* collider = slot.Component;
        if (slot.bDetached || !slot.bOccupied || slot.Owner != body.Owner || !collider ||
            collider->HasFlag(Core::OF_PendingDestroy) || !collider->m_bHasShape ||
            collider->m_Shape != ColliderComponent::EColliderShape::Sphere)
        {
            return false;
        }
        PhysicsShapeProxy proxy{};
        if (!BuildColliderWorldShape(EPhysicsProxyShape::Sphere, collider->m_Radius, collider->m_CapsuleHalfHeight,
                                     collider->m_HalfExtents, ownerTransform, collider->m_LocalPose, proxy))
        {
            return false;
        }
        outCenter = proxy.Sphere.Center;
        outRadius = proxy.Sphere.Radius;
        return true;
    }

    uint32_t PhysicsModule::GetCallbackCount(const ColliderComponent& component) const
    {
        uint32_t count = 0;
        for (const ColliderComponent::CallbackSlot& slot : component.m_OverlapBeginCallbacks)
        {
            count += slot.bOccupied ? 1u : 0u;
        }
        for (const ColliderComponent::CallbackSlot& slot : component.m_OverlapEndCallbacks)
        {
            count += slot.bOccupied ? 1u : 0u;
        }
        for (const ColliderComponent::CallbackSlot& slot : component.m_HitCallbacks)
        {
            count += slot.bOccupied ? 1u : 0u;
        }
        return count;
    }

    EPhysicsResult PhysicsModule::GetColliderRegistrationResult(const ColliderComponent& component) const
    {
        return component.m_LastRegistrationResult;
    }

    float PhysicsModule::GetColliderRadius(const ColliderComponent& component) const
    {
        return component.m_Radius;
    }

    void PhysicsModule::PrepareColliderGenerationWrap(ColliderComponent& component)
    {
        ColliderSlot& slot = m_ColliderSlots[component.m_ColliderHandle.Index];
        slot.Generation = UINT32_MAX;
        component.m_ColliderHandle.Generation = UINT32_MAX;
    }

    void PhysicsModule::PrepareBodyGenerationWrap(RigidBodyComponent& component)
    {
        BodySlot& slot = m_BodySlots[component.m_BodyHandle.Index];
        slot.Generation = UINT32_MAX;
        component.m_BodyHandle.Generation = UINT32_MAX;
    }

    void PhysicsModule::PrepareOverlapBeginGenerationWrap(
        ColliderComponent& component,
        PhysicsCallbackHandle& handle)
    {
        ColliderComponent::CallbackSlot& slot = component.m_OverlapBeginCallbacks[handle.Index];
        slot.Generation = UINT32_MAX;
        handle.Generation = UINT32_MAX;
    }

    bool PhysicsModule::IsBodyLifecycleActive(const BodySlot& body) const
    {
        if (!(body.bOccupied
            && body.Component != nullptr
            && body.Owner != nullptr
            && body.Component->IsActive()
            && body.Owner->IsActiveInHierarchy()
            && !body.Component->HasFlag(Core::OF_PendingDestroy)))
        {
            return false;
        }

        const ColliderComponent* collider = body.Owner->GetComponent<ColliderComponent>();
        const ColliderSlot* slot = collider ? FindColliderSlot(collider->m_ColliderHandle) : nullptr;
        if (collider != nullptr && (slot == nullptr || slot->Component != collider || slot->Owner != body.Owner))
        {
            collider = nullptr;
            const auto it = m_ColliderSlotByOwner.find(body.Owner);
            if (it != m_ColliderSlotByOwner.end())
            {
                const ColliderSlot& candidate = m_ColliderSlots[it->second];
                if (candidate.bOccupied && candidate.Owner == body.Owner)
                {
                    collider = candidate.Component;
                }
            }
        }
        // 登録された高さ場を持つ所有者は、剛体の速度や重力では動かさない。
        return !(collider != nullptr && collider->IsActive() && !collider->HasFlag(Core::OF_PendingDestroy)
            && collider->m_bHasShape && collider->m_Shape == ColliderComponent::EColliderShape::HeightField);
    }

    void PhysicsModule::DiscardBodyStepState(BodySlot& body)
    {
        body.PendingImpulse = Math::Vector3();
        body.PreStepPosition = Math::Vector3();
        body.bHadPreStepSnapshot = false;
    }

    bool PhysicsModule::IsColliderLifecycleActive(const ColliderSlot& collider) const
    {
        if (collider.bDetached)
        {
            return collider.bOccupied;
        }
        return collider.bOccupied && collider.Component != nullptr && collider.Owner != nullptr
            && collider.Component->m_bHasShape
            && collider.Component->IsActive() && collider.Owner->IsActiveInHierarchy()
            && !collider.Component->HasFlag(Core::OF_PendingDestroy)
            && (collider.Component->m_Shape == ColliderComponent::EColliderShape::HeightField
                || IsFiniteTransform(GetFreshWorldTransform(*collider.Owner)));
    }

    void PhysicsModule::UpdateRenderInterpolationDefault(BodySlot& body)
    {
        if (!body.bOccupied || !body.Owner)
            return;
        const bool dynamic = m_bInitialized && m_bBound && IsBodyLifecycleActive(body) &&
                             body.Component->m_BodyType == EPhysicsBodyType::Dynamic &&
                             body.Owner->GetParentEntity() == nullptr;
        body.Owner->SetDefaultRenderInterpolationEnabled(dynamic);
    }
    void PhysicsModule::ReconcileActiveStates()
    {
        for (ColliderSlot& collider : m_ColliderSlots)
        {
            if (collider.bOccupied)
            {
                collider.bActive = IsColliderLifecycleActive(collider);
            }
        }

        for (BodySlot& body : m_BodySlots)
        {
            if (!body.bOccupied)
            {
                continue;
            }

            UpdateRenderInterpolationDefault(body);
            body.bActive = false;
            if (!IsBodyLifecycleActive(body))
            {
                DiscardBodyStepState(body);
                continue;
            }
            if (body.Component->m_BodyType == EPhysicsBodyType::Dynamic
                && body.Owner->GetParentEntity() != nullptr)
            {
                DiscardBodyStepState(body);
                continue;
            }
            const auto it = m_ColliderSlotByOwner.find(body.Owner);
            if (it != m_ColliderSlotByOwner.end())
            {
                const ColliderSlot& collider = m_ColliderSlots[it->second];
                if (collider.bOccupied && collider.Owner == body.Owner && collider.bActive)
                {
                    body.bActive = true;
                }
            }
            if (!body.bActive)
            {
                DiscardBodyStepState(body);
            }
        }
    }

    // Kinematic の剛体は、物理で有効でない歩も、開始位置の控えがあれば移動量 / dt、なければ 0 を速度にする。
    // 照合で控えを捨てる前に、すべての Kinematic の剛体の速度をここで決める。
    // 物理で有効な剛体は、IntegrateDynamics が同じ式で求め直す。
    void PhysicsModule::UpdateKinematicVelocities(float fixedDeltaTime)
    {
        for (BodySlot& body : m_BodySlots)
        {
            if (!body.bOccupied || !body.Component || !body.Owner
                || body.Component->m_BodyType != EPhysicsBodyType::Kinematic)
            {
                continue;
            }

            if (body.bHadPreStepSnapshot)
            {
                body.Component->m_LinearVelocity =
                    (GetFreshWorldTransform(*body.Owner).position - body.PreStepPosition) / fixedDeltaTime;
            }
            else
            {
                body.Component->m_LinearVelocity = Math::Vector3();
            }
        }
    }

    void PhysicsModule::IntegrateDynamics(float fixedDeltaTime)
    {
        const Math::Vector3 gravity(0.0f, -kGravityAcceleration, 0.0f);
        for (BodySlot& body : m_BodySlots)
        {
            body.IntegratedVelocity = Math::Vector3();
            if (!body.bOccupied)
            {
                continue;
            }

            if (!body.bActive)
            {
                DiscardBodyStepState(body);
                continue;
            }

            if (body.Component->m_BodyType == EPhysicsBodyType::Kinematic)
            {
                // 物理で有効な剛体は積分時の位置で求め直し、先に積分した親の移動を含む従来の速度を保つ。
                if (body.bHadPreStepSnapshot)
                {
                    body.Component->m_LinearVelocity =
                        (GetFreshWorldTransform(*body.Owner).position - body.PreStepPosition) / fixedDeltaTime;
                }
                else
                {
                    body.Component->m_LinearVelocity = Math::Vector3();
                }
                body.PendingImpulse = Math::Vector3();
                body.bHadPreStepSnapshot = false;
                continue;
            }

            if (body.Component->m_BodyType != EPhysicsBodyType::Dynamic)
            {
                body.PendingImpulse = Math::Vector3();
                body.bHadPreStepSnapshot = false;
                continue;
            }

            body.Component->m_LinearVelocity += body.PendingImpulse / body.Component->m_Mass;
            body.PendingImpulse = Math::Vector3();
            body.bHadPreStepSnapshot = false;
            body.Component->m_LinearVelocity += gravity * (body.Component->m_GravityScale * fixedDeltaTime);
            // 積分後にキャラクターが剛体を押すと速度が変わるため、実際に移動に使った速度を控える。
            body.IntegratedVelocity = body.Component->m_LinearVelocity;
            MoveDynamicBody(body, body.IntegratedVelocity * fixedDeltaTime);
        }
    }

    Math::Vector3 PhysicsModule::SolverContact::RelativeVelocity() const
    {
        const Math::Vector3 first = FirstBody ? FirstBody->Component->m_LinearVelocity : Math::Vector3();
        const Math::Vector3 second = SecondBody ? SecondBody->Component->m_LinearVelocity : Math::Vector3();
        return second - first;
    }

    void PhysicsModule::SolverContact::ApplyImpulse(const Math::Vector3& impulse) const
    {
        if (FirstInverseMass > 0.0f)
        {
            FirstBody->Component->m_LinearVelocity -= impulse * FirstInverseMass;
        }
        if (SecondInverseMass > 0.0f)
        {
            SecondBody->Component->m_LinearVelocity += impulse * SecondInverseMass;
        }
    }

    Math::Vector3 PhysicsModule::SolverContact::RelativePositionCorrection() const
    {
        const Math::Vector3 first = FirstBody ? FirstBody->PositionCorrection : Math::Vector3();
        const Math::Vector3 second = SecondBody ? SecondBody->PositionCorrection : Math::Vector3();
        return second - first;
    }

    void PhysicsModule::SolverContact::ApplyPositionImpulse(const Math::Vector3& impulse) const
    {
        if (FirstInverseMass > 0.0f)
        {
            FirstBody->PositionCorrection -= impulse * FirstInverseMass;
        }
        if (SecondInverseMass > 0.0f)
        {
            SecondBody->PositionCorrection += impulse * SecondInverseMass;
        }
    }

    void PhysicsModule::ResolveContacts(float fixedDeltaTime)
    {
        // この歩では同じ設定を使い、処理中の変更は次の歩から反映する。
        const PhysicsContactSolverSettings settings = m_ContactSolverSettings;
        CollectContacts(fixedDeltaTime, settings);
        SolveContactVelocities(settings);
        SolveContactPositions(fixedDeltaTime, settings);

        m_PreviousContactImpulses.clear();
        m_PreviousContactImpulses.reserve(m_SolverContacts.size());
        for (const SolverContact& pair : m_SolverContacts)
        {
            if (pair.NormalImpulse > 0.0f)
            {
                // 重さを支える力積を少しずつ引き継ぐ。衝突時の大きな力積で次の歩に跳ねないよう、
                // 法線方向の増加を重力 1 歩分に抑え、接線方向も同じ比率で縮める。
                const float inverseMassSum = pair.FirstInverseMass + pair.SecondInverseMass;
                const float kept = std::min(pair.NormalImpulse,
                    pair.CarriedNormalImpulse + kGravityAcceleration * fixedDeltaTime / inverseMassSum);
                const Math::Vector3 impulse = pair.Contact.Normal * pair.NormalImpulse + pair.TangentImpulse;
                m_PreviousContactImpulses.push_back(ContactImpulse{
                    pair.First, pair.Second, impulse * (kept / pair.NormalImpulse)});

                m_PendingEvents.push_back(PendingPhysicsEvent{
                    EPhysicsEventType::Hit,
                    pair.First,
                    pair.Second,
                    pair.Contact,
                    pair.NormalImpulse,
                    pair.FirstSurface,
                    pair.SecondSurface});
            }
        }
        // 剛体へのポインタはこの歩で使い終わる。配列の容量は次の歩も使う。
        m_SolverContacts.clear();
    }

    void PhysicsModule::CollectContacts(float fixedDeltaTime, const PhysicsContactSolverSettings& settings)
    {
        const auto findMovingBody = [this](Core::Scene::BodyHandle handle) -> BodySlot*
        {
            BodySlot* body = FindBodySlot(handle);
            return body && body->bActive && body->Component->m_BodyType != EPhysicsBodyType::Static
                ? body : nullptr;
        };
        const auto stepDisplacement = [fixedDeltaTime](const BodySlot* body)
        {
            if (!body)
            {
                return Math::Vector3();
            }
            const Math::Vector3 velocity = body->Component->m_BodyType == EPhysicsBodyType::Kinematic
                ? body->Component->m_LinearVelocity : body->IntegratedVelocity;
            return velocity * fixedDeltaTime;
        };
        const auto physical = [this](const PhysicsShapeProxy& proxy)
        {
            return m_Engine && proxy.bHasSurface
                ? m_Engine->GetSurfaceRegistry().GetDesc(proxy.Surface).Physical
                : Core::Scene::SurfacePhysicalDesc{};
        };

        m_CurrentTriggerPairs.clear();
        auto previous = m_PreviousContactImpulses.cbegin();
        const auto previousEnd = m_PreviousContactImpulses.cend();
        // BuildCandidatePairs が (First, Second) の ColliderHandle 昇順に各組を 1 件だけ返す。
        // この順で集めれば、すべての反復と通知で同じ順序を使える。
        for (const PhysicsCandidatePair& candidate : m_WorkingBroadphase.GetCandidatePairs())
        {
            const PhysicsShapeProxy* firstProxy = m_WorkingBroadphase.GetPairProxy(candidate.FirstProxyIndex, candidate.First);
            const PhysicsShapeProxy* secondProxy = m_WorkingBroadphase.GetPairProxy(candidate.SecondProxyIndex, candidate.Second);
            if (!firstProxy || !secondProxy)
            {
                continue;
            }
            // 候補生成の実装が差し替わっても、接触/trigger生成前に対称規則を守る。
            if (!Core::Scene::CanPhysicsLayersInteract(firstProxy->Layer, firstProxy->Mask, secondProxy->Layer, secondProxy->Mask))
            {
                continue;
            }

            Math::GeometryContact contact;
            m_WorkingBroadphase.RecordNarrowPhaseTest();
            if (!PhysicsBroadphase::ComputeContact(*firstProxy, *secondProxy, contact))
            {
                continue;
            }

            ColliderSlot* firstCollider = FindColliderSlot(candidate.First);
            ColliderSlot* secondCollider = FindColliderSlot(candidate.Second);
            if (!firstCollider || !secondCollider)
            {
                continue;
            }
            if ((!firstCollider->bDetached && firstCollider->Component->m_bTrigger)
                || (!secondCollider->bDetached && secondCollider->Component->m_bTrigger))
            {
                m_CurrentTriggerPairs.push_back(TriggerPairState{
                    candidate.First, candidate.Second, contact, firstProxy->Surface, secondProxy->Surface});
                continue;
            }

            BodySlot* firstBody = findMovingBody(firstProxy->Body);
            BodySlot* secondBody = findMovingBody(secondProxy->Body);
            const float firstInverseMass = firstBody && firstBody->Component->m_BodyType == EPhysicsBodyType::Dynamic
                ? 1.0f / firstBody->Component->m_Mass : 0.0f;
            const float secondInverseMass = secondBody && secondBody->Component->m_BodyType == EPhysicsBodyType::Dynamic
                ? 1.0f / secondBody->Component->m_Mass : 0.0f;
            if (firstInverseMass + secondInverseMass <= 0.0f)
            {
                continue;
            }

            SolverContact& pair = m_SolverContacts.emplace_back();
            pair.First = candidate.First;
            pair.Second = candidate.Second;
            pair.Contact = contact;
            pair.FirstBody = firstBody;
            pair.SecondBody = secondBody;
            pair.FirstInverseMass = firstInverseMass;
            pair.SecondInverseMass = secondInverseMass;
            pair.FirstSurface = firstProxy->Surface;
            pair.SecondSurface = secondProxy->Surface;

            const auto first = physical(*firstProxy);
            const auto second = physical(*secondProxy);
            pair.Friction = std::sqrt(first.Friction) * std::sqrt(second.Friction);
            // ほかの接触の力積が加わる前の速さで、反発後の目標を決める。
            const float closingSpeed = -Math::VectorUtils::Dot(pair.RelativeVelocity(), contact.Normal);
            if (closingSpeed >= settings.RestitutionMinimumSpeed)
            {
                pair.TargetNormalSpeed = std::max(first.Restitution, second.Restitution) * closingSpeed;
            }

            const Math::Vector3 travel = stepDisplacement(secondBody) - stepDisplacement(firstBody);
            pair.StepSlide = travel - contact.Normal * Math::VectorUtils::Dot(travel, contact.Normal);

            // 前の歩の力積も同じ順に並ぶ。接触が途切れた組やトリガーになった組を読み飛ばす。
            while (previous != previousEnd && (previous->First < pair.First
                || (previous->First == pair.First && previous->Second < pair.Second)))
            {
                ++previous;
            }
            if (previous != previousEnd && previous->First == pair.First && previous->Second == pair.Second)
            {
                const float projection = Math::VectorUtils::Dot(previous->Impulse, contact.Normal);
                pair.CarriedNormalImpulse = std::max(0.0f, projection);
                pair.NormalImpulse = pair.CarriedNormalImpulse;
                pair.TangentImpulse = ClampTangentImpulse(
                    previous->Impulse - contact.Normal * projection, pair.Friction * pair.NormalImpulse);
                ++previous;
            }
        }
    }

    void PhysicsModule::SolveContactVelocities(const PhysicsContactSolverSettings& settings)
    {
        // 全接触の反発の目標が決まってから、前の歩から引き継いだ力積を速度に反映する。
        for (const SolverContact& pair : m_SolverContacts)
        {
            pair.ApplyImpulse(pair.Contact.Normal * pair.NormalImpulse + pair.TangentImpulse);
        }

        for (uint32_t iteration = 0; iteration < settings.IterationCount; ++iteration)
        {
            for (SolverContact& pair : m_SolverContacts)
            {
                const float inverseMassSum = pair.FirstInverseMass + pair.SecondInverseMass;
                const Math::Vector3& normal = pair.Contact.Normal;
                const float normalSpeed = Math::VectorUtils::Dot(pair.RelativeVelocity(), normal);
                const float normalImpulse = std::max(0.0f,
                    pair.NormalImpulse + (pair.TargetNormalSpeed - normalSpeed) / inverseMassSum);
                pair.ApplyImpulse(normal * (normalImpulse - pair.NormalImpulse));
                pair.NormalImpulse = normalImpulse;

                // 法線方向の力積を反映した速度から、接線方向の滑りを止める力積を求める。
                const Math::Vector3 velocity = pair.RelativeVelocity();
                const Math::Vector3 tangent = velocity - normal * Math::VectorUtils::Dot(velocity, normal);
                const Math::Vector3 tangentImpulse = ClampTangentImpulse(
                    pair.TangentImpulse - tangent / inverseMassSum, pair.Friction * pair.NormalImpulse);
                pair.ApplyImpulse(tangentImpulse - pair.TangentImpulse);
                pair.TangentImpulse = tangentImpulse;
            }
        }
    }

    void PhysicsModule::SolveContactPositions(float fixedDeltaTime, const PhysicsContactSolverSettings& settings)
    {
        // 速度を解いたときの摩擦の力積から、位置の補正を始める。
        for (SolverContact& pair : m_SolverContacts)
        {
            pair.PositionTangentImpulse = pair.TangentImpulse * fixedDeltaTime;
            pair.ApplyPositionImpulse(pair.PositionTangentImpulse);
        }

        for (uint32_t iteration = 0; iteration < settings.IterationCount; ++iteration)
        {
            for (SolverContact& pair : m_SolverContacts)
            {
                const Math::Vector3& normal = pair.Contact.Normal;
                const float inverseMassSum = pair.FirstInverseMass + pair.SecondInverseMass;

                // ほかの接触で動いた分も含め、この歩で実際に残った滑りを打ち消す。
                const Math::Vector3 correction = pair.RelativePositionCorrection();
                const Math::Vector3 slide = pair.StepSlide
                    + (correction - normal * Math::VectorUtils::Dot(correction, normal));
                const Math::Vector3 tangentImpulse = ClampTangentImpulse(
                    pair.PositionTangentImpulse - slide / inverseMassSum,
                    pair.Friction * pair.NormalImpulse * fixedDeltaTime);
                pair.ApplyPositionImpulse(tangentImpulse - pair.PositionTangentImpulse);
                pair.PositionTangentImpulse = tangentImpulse;

                // めり込みをわずかに残し、丸め誤差で接触と摩擦が途切れるのを防ぐ。
                const float remaining = pair.Contact.Depth - settings.AllowedPenetration
                    - Math::VectorUtils::Dot(pair.RelativePositionCorrection(), normal);
                const float positionImpulse = std::max(0.0f, pair.PositionImpulse + remaining / inverseMassSum);
                pair.ApplyPositionImpulse(normal * (positionImpulse - pair.PositionImpulse));
                pair.PositionImpulse = positionImpulse;
            }
        }

        for (BodySlot& body : m_BodySlots)
        {
            if (body.PositionCorrection != Math::Vector3())
            {
                MoveDynamicBody(body, body.PositionCorrection);
                body.PositionCorrection = Math::Vector3();
            }
        }
    }

    void PhysicsModule::BuildEventQueue()
    {
        for (const TriggerPairState& current : m_CurrentTriggerPairs)
        {
            bool bWasPresent = false;
            for (const TriggerPairState& previous : m_PreviousTriggerPairs)
            {
                if (previous.First == current.First && previous.Second == current.Second)
                {
                    bWasPresent = true;
                    break;
                }
            }
            if (!bWasPresent)
            {
                m_PendingEvents.push_back(PendingPhysicsEvent{
                    EPhysicsEventType::OverlapBegin,
                    current.First,
                    current.Second,
                    current.Contact,
                    0.0f,
                    current.FirstSurface,
                    current.SecondSurface});
            }
        }
        for (const TriggerPairState& previous : m_PreviousTriggerPairs)
        {
            bool bIsPresent = false;
            for (const TriggerPairState& current : m_CurrentTriggerPairs)
            {
                if (current.First == previous.First && current.Second == previous.Second)
                {
                    bIsPresent = true;
                    break;
                }
            }
            if (!bIsPresent)
            {
                const PhysicsShapeProxy* first = m_WorkingBroadphase.FindProxy(previous.First);
                const PhysicsShapeProxy* second = m_WorkingBroadphase.FindProxy(previous.Second);
                Math::GeometryContact contact = previous.Contact;
                contact.Depth = 0.0f;
                m_PendingEvents.push_back(PendingPhysicsEvent{
                    EPhysicsEventType::OverlapEnd,
                    previous.First,
                    previous.Second,
                    contact,
                    0.0f,
                    first ? first->Surface : previous.FirstSurface,
                    second ? second->Surface : previous.SecondSurface});
            }
        }
        m_PreviousTriggerPairs = m_CurrentTriggerPairs;
        m_PendingEventCount = static_cast<uint32_t>(m_PendingEvents.size());
    }

    void PhysicsModule::DispatchEvents()
    {
        struct DispatchReceiver
        {
            Core::Scene::ColliderHandle SelfHandle;
            Core::Scene::ColliderHandle OtherHandle;
            PhysicsContactEvent Event;
            Core::Container::VariableArray<Core::Delegate<void, const PhysicsContactEvent&>> Callbacks;
        };

        for (const PendingPhysicsEvent& pending : m_PendingEvents)
        {
            Core::Container::VariableArray<DispatchReceiver> receivers;
            receivers.reserve(2);
            for (uint32_t receiverIndex = 0; receiverIndex < 2; ++receiverIndex)
            {
                const Core::Scene::ColliderHandle selfHandle = receiverIndex == 0 ? pending.First : pending.Second;
                const Core::Scene::ColliderHandle otherHandle = receiverIndex == 0 ? pending.Second : pending.First;
                ColliderSlot* self = FindColliderSlot(selfHandle);
                ColliderSlot* other = FindColliderSlot(otherHandle);
                if (!self || self->bDetached || !self->bActive || self->Owner->IsPendingDestroy())
                {
                    continue;
                }
                if (pending.Type != EPhysicsEventType::OverlapEnd
                    && (!other || !other->bActive || (!other->bDetached && other->Owner->IsPendingDestroy())))
                {
                    continue;
                }

                DispatchReceiver receiver;
                receiver.SelfHandle = selfHandle;
                receiver.OtherHandle = otherHandle;
                receiver.Event.Self = selfHandle;
                receiver.Event.Other = otherHandle;
                receiver.Event.SelfSurface = receiverIndex == 0 ? pending.FirstSurface : pending.SecondSurface;
                receiver.Event.OtherSurface = receiverIndex == 0 ? pending.SecondSurface : pending.FirstSurface;
                receiver.Event.Contact = pending.Contact;
                receiver.Event.NormalImpulse = pending.NormalImpulse;
                if (receiverIndex != 0)
                {
                    receiver.Event.Contact.Normal *= -1.0f;
                }

                const Core::Container::VariableArray<ColliderComponent::CallbackSlot>* callbacks = nullptr;
                if (pending.Type == EPhysicsEventType::OverlapBegin)
                {
                    callbacks = &self->Component->m_OverlapBeginCallbacks;
                }
                else if (pending.Type == EPhysicsEventType::OverlapEnd)
                {
                    callbacks = &self->Component->m_OverlapEndCallbacks;
                }
                else
                {
                    callbacks = &self->Component->m_HitCallbacks;
                }

                for (const ColliderComponent::CallbackSlot& callback : *callbacks)
                {
                    if (callback.bOccupied && callback.Callback.IsBound())
                    {
                        receiver.Callbacks.push_back(callback.Callback);
                    }
                }
                receivers.push_back(std::move(receiver));
            }

            for (const DispatchReceiver& receiver : receivers)
            {
                for (const Core::Delegate<void, const PhysicsContactEvent>& callback : receiver.Callbacks)
                {
                    ColliderSlot* self = FindColliderSlot(receiver.SelfHandle);
                    ColliderSlot* other = FindColliderSlot(receiver.OtherHandle);
                    if (!self || self->bDetached || !self->bActive || self->Owner->IsPendingDestroy())
                    {
                        break;
                    }
                    if (pending.Type != EPhysicsEventType::OverlapEnd
                        && (!other || !other->bActive || (!other->bDetached && other->Owner->IsPendingDestroy())))
                    {
                        break;
                    }
                    callback(receiver.Event);
                    ++m_DispatchedEventCount;
                }
            }
        }
        m_PendingEvents.clear();
        m_PendingEventCount = 0;
    }

    void PhysicsModule::PublishSnapshot()
    {
        m_PublishedBroadphase.ShareStaticTreeFrom(m_WorkingBroadphase);
        BuildBroadphase(m_PublishedBroadphase);
        if (m_PublishedSnapshotSequence != UINT64_MAX)
        {
            ++m_PublishedSnapshotSequence;
        }
    }

    EPhysicsProxyMobility PhysicsModule::DetermineProxyMobility(const PhysicsShapeProxy& proxy) const
    {
        // ResolveContacts が接触を解く組（一方が Dynamic）と trigger の組だけを残すための分類。
        if (proxy.bTrigger)
        {
            return EPhysicsProxyMobility::Trigger;
        }
        if (proxy.Body.IsValid())
        {
            const EPhysicsBodyType bodyType = m_BodySlots[proxy.Body.Index].Component->m_BodyType;
            if (bodyType == EPhysicsBodyType::Dynamic)
            {
                return EPhysicsProxyMobility::Dynamic;
            }
            if (bodyType == EPhysicsBodyType::Kinematic)
            {
                return EPhysicsProxyMobility::Kinematic;
            }
        }
        return EPhysicsProxyMobility::Static;
    }

    void PhysicsModule::BuildBroadphase(PhysicsBroadphase& outBroadphase, bool bRefreshLifecycle) const
    {
        const auto isProxyStatic = [this](const PhysicsShapeProxy& proxy)
        {
            if (!proxy.Body.IsValid())
            {
                return true;
            }
            const EPhysicsBodyType bodyType = m_BodySlots[proxy.Body.Index].Component->m_BodyType;
            return bodyType != EPhysicsBodyType::Dynamic && bodyType != EPhysicsBodyType::Kinematic;
        };

        Core::Container::VariableArray<PhysicsShapeProxy> proxies;
        for (const ColliderSlot& slot : m_ColliderSlots)
        {
            if (slot.bDetached || !slot.bOccupied || (bRefreshLifecycle ? !IsColliderLifecycleActive(slot) : !slot.bActive))
            {
                continue;
            }

            const Math::Transform transform = GetFreshWorldTransform(*slot.Owner);
            PhysicsShapeProxy proxy;
            proxy.Collider = slot.Component->m_ColliderHandle;
            proxy.Entity = slot.Owner->GetEntityHandle();
            proxy.bHasEntity = proxy.Entity.IsValid();
            proxy.Layer = slot.Component->m_CollisionLayer;
            proxy.Mask = slot.Component->m_CollisionMask;
            proxy.UserData = slot.Component->m_UserData;
            proxy.bTrigger = slot.Component->m_bTrigger;
            proxy.SurfaceId = slot.Component->m_SurfaceId;
            proxy.Surface = slot.Component->m_Surface;
            proxy.bHasSurface = !slot.Component->SurfaceName.Get().empty();
            EPhysicsProxyShape shape;
            switch (slot.Component->m_Shape)
            {
            case ColliderComponent::EColliderShape::Sphere:
                shape = EPhysicsProxyShape::Sphere;
                break;
            case ColliderComponent::EColliderShape::Box:
                shape = EPhysicsProxyShape::Box;
                break;
            case ColliderComponent::EColliderShape::Capsule:
                shape = EPhysicsProxyShape::Capsule;
                break;
            case ColliderComponent::EColliderShape::HeightField:
                if (!BuildHeightFieldWorldShape(slot.Component->m_HeightField, transform, slot.Component->m_LocalPose, proxy))
                {
                    if (!slot.Component->m_bHeightFieldTransformWarning)
                    {
                        WarnHeightFieldTransformRejected(*slot.Owner);
                        slot.Component->m_bHeightFieldTransformWarning = true;
                    }
                    continue;
                }
                slot.Component->m_bHeightFieldTransformWarning = false;
                if (m_Engine)
                {
                    const auto& terrain = m_Engine->GetTerrainSystem();
                    proxy.TileResidency = terrain.GetTileResidency();
                    proxy.HoleStates = terrain.GetHoleStates(*proxy.HeightField);
                }
                proxy.Mobility = DetermineProxyMobility(proxy);
                proxy.bStatic = isProxyStatic(proxy);
                proxies.push_back(proxy);
                continue;
            case ColliderComponent::EColliderShape::Convex:
                shape = EPhysicsProxyShape::Convex;
                break;
            case ColliderComponent::EColliderShape::None:
            default:
                continue;
            }
            proxy.Body = FindBodyHandle(*slot.Owner, bRefreshLifecycle);
            proxy.Mobility = DetermineProxyMobility(proxy);
            proxy.bStatic = isProxyStatic(proxy);
            if (shape == EPhysicsProxyShape::Convex)
            {
                // 作業用と公開用の写しで同じ凸包を二度作らず、動かない凸包のポインタを保って静的な木の署名を変えない。
                auto& convex = slot.Component->m_Convex;
                const Math::Transform& localPose = slot.Component->m_LocalPose;
                if (Core::Container::IsValid(convex.World) && convex.OwnerTransform == transform && convex.LocalPose == localPose)
                {
                    proxy.Shape = shape;
                    proxy.Convex = convex.World;
                }
                else
                {
                    if (!BuildConvexWorldShape(convex.Local, transform, localPose, proxy))
                    {
                        continue;
                    }
                    convex.World = proxy.Convex;
                    convex.OwnerTransform = transform;
                    convex.LocalPose = localPose;
                }
            }
            else if (!BuildColliderWorldShape(shape, slot.Component->m_Radius, slot.Component->m_CapsuleHalfHeight,
                                              slot.Component->m_HalfExtents, transform, slot.Component->m_LocalPose, proxy))
            {
                continue;
            }
            proxies.push_back(proxy);
        }
        Core::Container::VariableArray<uint64_t> chunkKeys;
        chunkKeys.reserve(m_StaticColliderChunks.size());
        for (const auto& entry : m_StaticColliderChunks)
        {
            chunkKeys.push_back(entry.first);
        }
        std::sort(chunkKeys.begin(), chunkKeys.end());
        for (uint64_t key : chunkKeys)
        {
            const auto& chunk = m_StaticColliderChunks.at(key);
            proxies.insert(proxies.end(), chunk.Proxies.begin(), chunk.Proxies.end());
        }
        outBroadphase.SetProxies(std::move(proxies));
    }

    void PhysicsModule::ResetTransientState()
    {
        m_PendingStaticColliderChunkOperations.clear();
        for (const auto& entry : m_StaticColliderChunks)
        {
            for (uint32_t index : entry.second.SlotIndices)
            {
                ReleaseColliderSlot(index);
            }
        }
        m_StaticColliderChunks.clear();
        m_ScatterColliderBinding.Reset();
        for (BodySlot& body : m_BodySlots)
        {
            if (body.bOccupied && body.Owner)
            {
                body.Owner->SetDefaultRenderInterpolationEnabled(false);
                if (auto* character = body.Owner->GetComponent<CharacterBodyComponent>())
                {
                    character->ResetMotion(false);
                    character->m_bFixedRequest = false;
                }
            }
            body.PendingImpulse = Math::Vector3();
            body.PreStepPosition = Math::Vector3();
            body.bHadPreStepSnapshot = false;
        }

        m_PreviousContactImpulses.clear();
        m_PreviousTriggerPairs.clear();
        m_CurrentTriggerPairs.clear();
        m_PendingEvents.clear();
        m_WorkingBroadphase.SetProxies(Core::Container::VariableArray<PhysicsShapeProxy>());
        m_PublishedBroadphase.SetProxies(Core::Container::VariableArray<PhysicsShapeProxy>());
        m_DuplicateDiagnosticCount = 0;
        m_DispatchedEventCount = 0;
        m_PendingEventCount = 0;
        m_LastDiagnostic = EPhysicsDiagnostic::None;
        m_bHasPublishedSnapshot = false;
        m_PublishedSnapshotSequence = 0;
        // 読み込み前の登録簿も改訂番号 0 を持つため、再初期化直後は未解決として扱う。
        m_SurfaceRegistryRevision = UINT64_MAX;
    }

    Math::Transform PhysicsModule::GetFreshWorldTransform(const Core::Entity& entity) const
    {
        const Math::Transform localTransform = entity.GetLocalTransform();
        const Core::Entity* parent = entity.GetParentEntity();
        if (parent == nullptr)
        {
            return localTransform;
        }
        return GetFreshWorldTransform(*parent) * localTransform;
    }

    Core::Scene::BodyHandle PhysicsModule::FindBodyHandle(const Core::Entity& owner, bool bRefreshLifecycle) const
    {
        const auto it = m_BodySlotByOwner.find(&owner);
        if (it == m_BodySlotByOwner.end())
        {
            return Core::Scene::BodyHandle{};
        }

        const BodySlot& slot = m_BodySlots[it->second];
        // refreshでは当該ownerの有効colliderが既に確認済み。simulation cacheは書き換えない。
        const bool bActive = bRefreshLifecycle
            ? IsBodyLifecycleActive(slot) && !(slot.Component->m_BodyType == EPhysicsBodyType::Dynamic && owner.GetParentEntity() != nullptr)
            : slot.bActive;
        if (bActive)
        {
            return slot.Component->m_BodyHandle;
        }
        return Core::Scene::BodyHandle{};
    }

    PhysicsModule::ColliderSlot* PhysicsModule::FindColliderSlot(Core::Scene::ColliderHandle handle)
    {
        if (!handle.IsValid() || handle.Index >= m_ColliderSlots.size())
        {
            return nullptr;
        }
        ColliderSlot& slot = m_ColliderSlots[handle.Index];
        return slot.bOccupied && slot.Generation == handle.Generation ? &slot : nullptr;
    }

    const PhysicsModule::ColliderSlot* PhysicsModule::FindColliderSlot(Core::Scene::ColliderHandle handle) const
    {
        if (!handle.IsValid() || handle.Index >= m_ColliderSlots.size())
        {
            return nullptr;
        }
        const ColliderSlot& slot = m_ColliderSlots[handle.Index];
        return slot.bOccupied && slot.Generation == handle.Generation ? &slot : nullptr;
    }

    PhysicsModule::BodySlot* PhysicsModule::FindBodySlot(Core::Scene::BodyHandle handle)
    {
        if (!handle.IsValid() || handle.Index >= m_BodySlots.size())
        {
            return nullptr;
        }
        BodySlot& slot = m_BodySlots[handle.Index];
        return slot.bOccupied && slot.Generation == handle.Generation ? &slot : nullptr;
    }

    void PhysicsModule::MoveDynamicBody(BodySlot& body, const Math::Vector3& displacement)
    {
        if (!body.bActive || !IsBodyLifecycleActive(body)
            || body.Component->m_BodyType != EPhysicsBodyType::Dynamic
            || body.Owner->GetParentEntity() != nullptr)
        {
            return;
        }
        body.Owner->SetLocalPosition(body.Owner->GetLocalTransform().position + displacement);
    }

    void PhysicsModule::ReleaseColliderSlot(uint32_t index)
    {
        ColliderSlot& slot = m_ColliderSlots[index];
        if (!slot.bDetached && slot.Owner)
        {
            if (auto* character = slot.Owner->GetComponent<CharacterBodyComponent>())
            {
                character->ResetMotion(true);
            }
            const auto it = m_ColliderSlotByOwner.find(slot.Owner);
            if (it != m_ColliderSlotByOwner.end() && it->second == index)
            {
                m_ColliderSlotByOwner.erase(it);
            }
        }
        slot.bDetached = false;
        slot.ChunkKey = 0;
        slot.Component = nullptr;
        slot.Owner = nullptr;
        slot.bOccupied = false;
        slot.bActive = false;
        if (slot.Generation == UINT32_MAX)
        {
            slot.bRetired = true;
            return;
        }
        ++slot.Generation;
        m_FreeColliderSlotIndices.push_back(index);
    }

    void PhysicsModule::ReleaseBodySlot(uint32_t index)
    {
        BodySlot& slot = m_BodySlots[index];
        if (slot.Owner)
        {
            slot.Owner->SetDefaultRenderInterpolationEnabled(false);
            if (auto* character = slot.Owner->GetComponent<CharacterBodyComponent>())
                character->ResetMotion(true);
        }
        const auto it = m_BodySlotByOwner.find(slot.Owner);
        if (it != m_BodySlotByOwner.end() && it->second == index)
        {
            m_BodySlotByOwner.erase(it);
        }
        slot.Component = nullptr;
        slot.Owner = nullptr;
        slot.bOccupied = false;
        slot.bActive = false;
        slot.PendingImpulse = Math::Vector3();
        slot.PreStepPosition = Math::Vector3();
        slot.bHadPreStepSnapshot = false;
        if (slot.Generation == UINT32_MAX)
        {
            slot.bRetired = true;
            return;
        }
        ++slot.Generation;
        m_FreeBodySlotIndices.push_back(index);
    }

    bool PhysicsModule::IsOwnerThread() const
    {
        return m_OwnerThreadId == Thread::Thread::GetCurrentThreadId();
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::GetPublishedSnapshotSequence(uint64_t& outSequence) const
    {
        outSequence = 0;
        const Core::Scene::EPhysicsSceneQueryResult readiness = GetReadinessResult();
        if (readiness != Core::Scene::EPhysicsSceneQueryResult::Success)
        {
            return readiness;
        }

        outSequence = m_PublishedSnapshotSequence;
        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    Core::Scene::EPhysicsSceneQueryResult PhysicsModule::GetReadinessResult() const
    {
        if (!IsOwnerThread())
        {
            return Core::Scene::EPhysicsSceneQueryResult::WrongThread;
        }

        if (!m_bInitialized || !m_bHasPublishedSnapshot)
        {
            return Core::Scene::EPhysicsSceneQueryResult::NotReady;
        }

        return Core::Scene::EPhysicsSceneQueryResult::Success;
    }

    IPhysicsModule* RegisterPhysicsModule(Core::Module::ModuleRegistry& registry)
    {
        if (IPhysicsModule* existing = FindPhysicsModule(registry))
        {
            return existing;
        }

        return dynamic_cast<IPhysicsModule*>(
            registry.Register(Core::Container::MakeUnique<PhysicsModule>()));
    }

    IPhysicsModule* FindPhysicsModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IPhysicsModule*>(registry.FindModule(Core::Identity(kPhysicsModuleName)));
    }
} // namespace NorvesLib::Modules::Physics
