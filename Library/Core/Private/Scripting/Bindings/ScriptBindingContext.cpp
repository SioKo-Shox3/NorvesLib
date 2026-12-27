// 束縛で使うサービスと時間を保持し、実行中の文脈から World や Entity の参照を解決する。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include "Component/Component.h"
#include "Ecs/EcsScheduler.h"
#include "Engine/NorvesEngine.h"
#include "Engine/TimeSystem.h"
#include "FileStream/FileStream.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/EntityRefId.h"
#include "Object/PrefabAsset.h"
#include "Object/ResourceRegistry.h"
#include "Object/World.h"
#include "Scene/SceneSerializer.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Text/IdentityPool.h"

#include <angelscript.h>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        constexpr asPWORD kScriptBindingContextUserDataType = 0x4E534243u;
        constexpr size_t kMaxPendingScriptEvents = 1024;

        void ConstructScriptEvent(ScriptEventValue* event)
        {
            new (event) ScriptEventValue();
        }

        void CopyConstructScriptEvent(const ScriptEventValue& other, ScriptEventValue* event)
        {
            new (event) ScriptEventValue(other);
        }

        void DestroyScriptEvent(ScriptEventValue* event)
        {
            event->~ScriptEventValue();
        }

        ScriptEventValue& AssignScriptEvent(const ScriptEventValue& other, ScriptEventValue& event)
        {
            return event = other;
        }

        bool UnsubscribeEvent(asQWORD id)
        {
            ScriptBindingContext* context = ScriptBindingContext::FromActiveContext();
            return context != nullptr && context->RemoveSubscription(id);
        }

        float SanitizeDeltaSeconds(float deltaSeconds)
        {
            return std::isfinite(deltaSeconds) && deltaSeconds >= 0.0f ? deltaSeconds : 0.0f;
        }

        uint32_t AdvanceGeneration(uint32_t generation)
        {
            ++generation;
            return generation == 0 ? 1 : generation;
        }

        StableClassId MakeSceneStableClassId(const IClass& cls)
        {
            return MakeStableSchemaId("NorvesLib", "Class", cls.GetClassName().GetView());
        }

        const IClass* FindSceneClassByStableId(StableClassId classId)
        {
            for (const IClass* cls : ClassRegistry::Get().GetAllClasses())
            {
                if (cls && MakeSceneStableClassId(*cls) == classId)
                {
                    return cls;
                }
            }
            return nullptr;
        }

        const IClass* FindSceneRecordClass(const Scene::SceneObjectRecord& record)
        {
            if (!record.ClassName.empty())
            {
                if (const IClass* cls = ClassRegistry::Get().FindClass(Identity(record.ClassName)))
                {
                    return cls;
                }
            }
            return record.ClassId != InvalidSchemaId ? FindSceneClassByStableId(record.ClassId) : nullptr;
        }

        const ClassProperty* FindSceneRecordProperty(const IClass& cls, const Scene::ScenePropertyRecord& record)
        {
            if (!record.Name.empty())
            {
                if (const ClassProperty* property = cls.GetProperty(Identity(record.Name)))
                {
                    return property;
                }
            }
            if (record.PropertyId != InvalidSchemaId)
            {
                for (const ClassProperty* property : cls.GetAllProperties())
                {
                    if (property && MakeStableSchemaId("NorvesLib", "Property", cls.GetClassName().GetView(),
                                                       property->GetName().GetView()) == record.PropertyId)
                    {
                        return property;
                    }
                }
            }
            return nullptr;
        }

        bool TryParseSceneReference(const Container::String& text, uint64_t& rootIndex,
                                    SubtreeSnapshotAliasId& alias)
        {
            // 現行形式も旧形式から移行した値も、参照先は「ルートの添字:alias」で表す。
            const size_t separator = text.find(':');
            if (separator == Container::String::npos)
            {
                return false;
            }
            const char* first = text.c_str();
            const char* colon = first + separator;
            const char* last = first + text.size();
            const auto rootResult = std::from_chars(first, colon, rootIndex);
            const auto aliasResult = std::from_chars(colon + 1, last, alias);
            return rootResult.ec == std::errc{} && rootResult.ptr == colon &&
                   aliasResult.ec == std::errc{} && aliasResult.ptr == last &&
                   rootIndex <= (std::numeric_limits<size_t>::max)() && alias != InvalidSubtreeSnapshotAliasId;
        }

        bool AddSpawnTransformOverride(PrefabOverrideSet& overrides, SubtreeSnapshotAliasId rootAlias,
                                       const IClass& cls, const Identity& propertyName, const PropertyValue& value)
        {
            const ClassProperty* property = cls.GetProperty(propertyName);
            if (!property || property->GetRuntimeTypeId() != value.GetType())
            {
                return false;
            }

            const TypeInfo* typeInfo = TypeRegistry::Get().Find(property->GetRuntimeTypeId());
            if (!typeInfo || typeInfo->StableId == InvalidSchemaId)
            {
                return false;
            }

            PrefabPropertyOverride propertyOverride;
            propertyOverride.Target.Alias = rootAlias;
            // 継承したプロパティも、Prefab の復元時はルートの実クラス名で照合する。
            propertyOverride.Value.Property = MakeStableSchemaId(
                "NorvesLib", "Property", cls.GetClassName().GetView(), property->GetName().GetView());
            propertyOverride.Value.Type = typeInfo->StableId;
            if (!value.Serialize(propertyOverride.Value.SerializedValue))
            {
                return false;
            }

            overrides.Properties.push_back(std::move(propertyOverride));
            return true;
        }

        Entity* FindEntityInSubtree(Entity* entity, Container::StringView name)
        {
            if (entity->IsPendingDestroy())
            {
                return nullptr;
            }

            const Container::String& entityName = *entity->getName();
            if (Container::StringView(entityName) == name)
            {
                return entity;
            }

            for (Entity* child : entity->GetChildEntities())
            {
                if (Entity* found = FindEntityInSubtree(child, name))
                {
                    return found;
                }
            }
            return nullptr;
        }
    }

    struct ScriptBindingContext::SceneReferencePlan
    {
        Container::UnorderedMap<SubtreeSnapshotAliasId, SubtreeSnapshotAliasId> EntityAliases;
        Container::VariableArray<SceneReferenceFixup> Fixups;
        size_t SpawnRootIndex = 0;
        bool bMatchingTree = true;
        bool bHasExternalReferences = false;

        void CollectObject(const Scene::SceneObjectRecord& record, const IClass& cls,
                           SubtreeSnapshotAliasId ownerAlias, bool bComponent)
        {
            for (const Scene::ScenePropertyRecord& propertyRecord : record.Properties)
            {
                uint64_t rootIndex = 0;
                SubtreeSnapshotAliasId targetAlias = InvalidSubtreeSnapshotAliasId;
                if (!TryParseSceneReference(propertyRecord.Value, rootIndex, targetAlias))
                {
                    continue;
                }
                const ClassProperty* property = FindSceneRecordProperty(cls, propertyRecord);
                const TypeId referenceType = TypeRegistry::Get().GetTypeId<EntityRefId>();
                if (!property || property->GetRuntimeTypeId() != referenceType ||
                    ShouldSkipPrefabRestoreProperty(cls, *property))
                {
                    continue;
                }
                const TypeInfo* typeInfo = TypeRegistry::Get().Find(referenceType);
                if (!typeInfo || (propertyRecord.TypeName != typeInfo->Name && propertyRecord.TypeId != typeInfo->StableId))
                {
                    continue;
                }

                if (rootIndex == SpawnRootIndex)
                {
                    Fixups.push_back({ownerAlias, targetAlias, property, bComponent});
                }
                else
                {
                    bHasExternalReferences = true;
                }
            }
        }

        void CollectEntity(const Scene::SceneEntityRecord& record, const EntitySubtreeSnapshotNode& node,
                           const IClass& cls)
        {
            if (MakeSceneStableClassId(cls) != node.Object.Class)
            {
                bMatchingTree = false;
                return;
            }
            EntityAliases[record.Alias] = node.Alias;
            CollectObject(record.Object, cls, node.Alias, false);

            // SceneSerializer の照合と同じ除外条件で、残った記録を節の順番に対応させる。
            size_t componentIndex = 0;
            for (const Scene::SceneComponentRecord& componentRecord : record.Components)
            {
                const IClass* componentClass = FindSceneRecordClass(componentRecord.Object);
                if (!componentClass || !componentClass->IsChildOf(Component::Component::StaticClass()))
                {
                    continue;
                }
                if (componentIndex == node.Components.size())
                {
                    bMatchingTree = false;
                    return;
                }
                const ComponentSubtreeSnapshot& component = node.Components[componentIndex++];
                if (MakeSceneStableClassId(*componentClass) != component.Object.Class)
                {
                    bMatchingTree = false;
                    return;
                }
                CollectObject(componentRecord.Object, *componentClass, component.Alias, true);
            }

            size_t childIndex = 0;
            for (const Scene::SceneEntityRecord& childRecord : record.Children)
            {
                const IClass* childClass = FindSceneRecordClass(childRecord.Object);
                if (!childClass || !childClass->IsChildOf(Entity::StaticClass()))
                {
                    continue;
                }
                if (childIndex == node.Children.size())
                {
                    bMatchingTree = false;
                    return;
                }
                CollectEntity(childRecord, node.Children[childIndex++], *childClass);
                if (!bMatchingTree)
                {
                    return;
                }
            }
            if (componentIndex != node.Components.size() || childIndex != node.Children.size())
            {
                bMatchingTree = false;
            }
        }
    };

    ScriptBindingContext::ScriptBindingContext() = default;

    ScriptBindingContext::~ScriptBindingContext()
    {
        SetWorld(nullptr);
    }

    void ScriptBindingContext::SetWorld(World* world)
    {
        if (m_World == world)
        {
            return;
        }

        if (m_World != nullptr)
        {
            m_World->RemoveEntityRemovedListener(&ScriptBindingContext::HandleEntityRemoved, this);
        }
        ClearEntityHandles();
        ClearPrefabCache();

        m_World = world;
        if (m_World != nullptr)
        {
            m_World->AddEntityRemovedListener(&ScriptBindingContext::HandleEntityRemoved, this);
        }
    }

    World* ScriptBindingContext::GetWorld() const
    {
        return m_World;
    }

    void ScriptBindingContext::SetShuttingDown(bool bShuttingDown)
    {
        m_bShuttingDown = bShuttingDown;
    }

    bool ScriptBindingContext::IsShuttingDown() const
    {
        return m_bShuttingDown;
    }

    ScriptBindingContext::CurrentBindingScope::CurrentBindingScope(
        ScriptBindingContext& context, asIScriptContext& scriptContext, const ScriptBindingHandle& binding)
        : m_Context(context)
        , m_ScriptContext(scriptContext)
        , m_Binding(binding)
        , m_Previous(context.m_CurrentBinding)
    {
        m_Context.m_CurrentBinding = this;
    }

    ScriptBindingContext::CurrentBindingScope::~CurrentBindingScope()
    {
        m_Context.m_CurrentBinding = m_Previous;
    }

    ScriptBindingHandle ScriptBindingContext::GetCurrentBinding() const
    {
        // VM はネイティブから呼んだコンストラクタやデストラクタに同じ文脈を借りることがある。
        if (m_CurrentBinding != nullptr && &m_CurrentBinding->m_ScriptContext == asGetActiveContext() &&
            !m_CurrentBinding->m_ScriptContext.IsNested())
        {
            return m_CurrentBinding->m_Binding;
        }
        return {};
    }

    uint64_t ScriptBindingContext::MakeSubscriptionId(uint32_t index, uint32_t generation)
    {
        return (static_cast<uint64_t>(generation) << 32) | index;
    }

    // そのフレームの固定ステップのループが終わった後、段 LateTick の先頭でイベントをまとめて配送する。
    // World の変換更新や PostPhysics 以降の群の Tick より先に走らせる。
    // 既存の系には登録の逆順で AddAfter を付け、登録順による衝突の制約との循環を避ける。
    bool ScriptBindingContext::EnsureEventDeliverySystem(World& world)
    {
        constexpr const char* systemName = "Script.DeliverEvents";
        Ecs::SystemScheduler& scheduler = world.GetScheduler();
        if (scheduler.FindSystem(systemName) != Ecs::kInvalidEcsSystem)
        {
            return true;
        }

        Ecs::SystemDesc desc;
        desc.Name = systemName;
        desc.Stage = scheduler.FindStage("LateTick");
        desc.Thread = ThreadPolicy::GameThreadOnly;
        desc.Run = [](void*, const Ecs::EcsSystemContext&)
        {
            ScriptRuntime& runtime = GEngine.GetScriptRuntime();
            if (runtime.IsInitialized())
            {
                runtime.DeliverPendingEvents();
            }
        };
        const Ecs::EcsSystemId deliverySystem = desc.Stage == Ecs::kInvalidEcsStage
            ? Ecs::kInvalidEcsSystem : scheduler.RegisterSystem(desc);
        if (deliverySystem == Ecs::kInvalidEcsSystem)
        {
            NORVES_LOG_WARNING("Scripting", "段 LateTick に系 %s を登録できません", systemName);
            return false;
        }

        constexpr char lateTickScopePrefix[] = "Ecs.Sys.LateTick.";
        for (Ecs::EcsSystemId system = deliverySystem; system > 0;)
        {
            --system;
            const char* scopeName = scheduler.GetSystemScopeName(system);
            if (std::strncmp(scopeName, lateTickScopePrefix, sizeof(lateTickScopePrefix) - 1) == 0 &&
                !scheduler.AddAfter(system, deliverySystem))
            {
                NORVES_LOG_WARNING("Scripting", "段 LateTick で系 %s を系 %s の後に配置できません", scopeName, systemName);
                return false;
            }
        }
        return true;
    }

    uint64_t ScriptBindingContext::AddSubscription(asIScriptFunction* callback, IScriptEventSource* source)
    {
        const ScriptBindingHandle owner = GetCurrentBinding();
        if (m_bShuttingDown || !owner.IsValid() || callback == nullptr || source == nullptr ||
            m_World == nullptr || !EnsureEventDeliverySystem(*m_World))
        {
            return 0;
        }

        uint32_t index = 0;
        for (; index < m_EventSubscriptions.size(); ++index)
        {
            const EventSubscription& entry = m_EventSubscriptions[index];
            // 世代を使い切った番号は再利用せず、過去に発行した ID と重ならないようにする。
            if (entry.Callback == nullptr && entry.Generation != UINT32_MAX)
            {
                break;
            }
        }
        if (index == UINT32_MAX)
        {
            return 0;
        }
        if (index == m_EventSubscriptions.size())
        {
            m_EventSubscriptions.emplace_back();
        }

        EventSubscription& entry = m_EventSubscriptions[index];
        callback->AddRef();
        entry = {callback, source, owner, entry.Generation + 1};
        return MakeSubscriptionId(index, entry.Generation);
    }

    const ScriptBindingContext::EventSubscription* ScriptBindingContext::FindSubscription(uint64_t subscriptionId) const
    {
        const uint32_t index = static_cast<uint32_t>(subscriptionId);
        const uint32_t generation = static_cast<uint32_t>(subscriptionId >> 32);
        if (generation == 0 || index >= m_EventSubscriptions.size())
        {
            return nullptr;
        }
        const EventSubscription& entry = m_EventSubscriptions[index];
        return entry.Callback != nullptr && entry.Generation == generation ? &entry : nullptr;
    }

    bool ScriptBindingContext::RemoveSubscription(uint64_t subscriptionId)
    {
        const EventSubscription* entry = FindSubscription(subscriptionId);
        if (entry == nullptr)
        {
            return false;
        }

        const EventSubscription removed = *entry;
        m_EventSubscriptions[static_cast<uint32_t>(subscriptionId)] = {nullptr, nullptr, {}, removed.Generation};
        // 源はここで自分自身を破棄したり、別の購読を外したりできる。
        try
        {
            removed.Source->OnScriptSubscriptionReleased(subscriptionId);
        }
        catch (...)
        {
            NORVES_LOG_ERROR("Scripting", "イベントの購読解除を源に通知した際に例外が発生しました（ID %llu）",
                            static_cast<unsigned long long>(subscriptionId));
        }
        removed.Callback->Release();
        return true;
    }

    void ScriptBindingContext::RemoveSubscriptionsOwnedBy(uint32_t slotIndex)
    {
        // 入れ子の呼び出しで束縛を解放した場合、復帰したスクリプトから同じ束縛に購読を足せないようにする。
        for (CurrentBindingScope* scope = m_CurrentBinding; scope != nullptr; scope = scope->m_Previous)
        {
            if (scope->m_Binding.SlotIndex == slotIndex)
            {
                scope->m_Binding.Reset();
            }
        }
        for (uint32_t index = 0; index < m_EventSubscriptions.size(); ++index)
        {
            const EventSubscription& entry = m_EventSubscriptions[index];
            if (entry.Callback != nullptr && entry.Owner.SlotIndex == slotIndex)
            {
                RemoveSubscription(MakeSubscriptionId(index, entry.Generation));
            }
        }
    }

    void ScriptBindingContext::RemoveAllSubscriptions()
    {
        for (uint32_t index = 0; index < m_EventSubscriptions.size(); ++index)
        {
            const EventSubscription& entry = m_EventSubscriptions[index];
            if (entry.Callback != nullptr)
            {
                RemoveSubscription(MakeSubscriptionId(index, entry.Generation));
            }
        }
    }

    bool ScriptBindingContext::EnqueueEvent(uint64_t subscriptionId, const ScriptEventPayload& payload)
    {
        if (m_bShuttingDown || FindSubscription(subscriptionId) == nullptr)
        {
            return false;
        }
        if (m_PendingEvents.size() >= kMaxPendingScriptEvents)
        {
            if (m_DroppedEventCount++ == 0)
            {
                NORVES_LOG_WARNING("Scripting", "イベントの配送キューが満杯のため、追加のイベントを破棄します（上限 %zu）",
                                   kMaxPendingScriptEvents);
            }
            return false;
        }

        m_PendingEvents.push_back({subscriptionId, payload.Kind, MakeEntityRef(payload.Self), MakeEntityRef(payload.Other),
                                   payload.Point, payload.Normal, payload.Value, payload.IntValue, payload.Name.ToString()});
        return true;
    }

    void ScriptBindingContext::PollEventSources()
    {
        Container::VariableArray<uint64_t> subscriptions;
        for (uint32_t index = 0; index < m_EventSubscriptions.size(); ++index)
        {
            const EventSubscription& entry = m_EventSubscriptions[index];
            if (entry.Callback != nullptr)
            {
                subscriptions.push_back(MakeSubscriptionId(index, entry.Generation));
            }
        }
        for (const uint64_t id : subscriptions)
        {
            if (const EventSubscription* entry = FindSubscription(id))
            {
                try
                {
                    entry->Source->PollScriptEvents(id);
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "イベントの源の状態を確認した際に例外が発生しました（ID %llu）",
                                    static_cast<unsigned long long>(id));
                }
            }
        }
    }

    Container::VariableArray<PendingScriptEvent> ScriptBindingContext::TakePendingEvents()
    {
        Container::VariableArray<PendingScriptEvent> events;
        m_PendingEvents.swap(events);
        return events;
    }

    void ScriptBindingContext::ClearPendingEvents()
    {
        m_PendingEvents.clear();
    }

    Entity* ScriptBindingContext::ResolveEntityRef(const void* scriptEntityRef) const
    {
        return scriptEntityRef != nullptr ? ResolveEntity(*static_cast<const ScriptEntityRef*>(scriptEntityRef)) : nullptr;
    }

    Entity* ScriptBindingContext::SpawnSceneFile(const Container::String& path, const Math::Vector3& position,
                                                 const Math::Quaternion& rotation)
    {
        if (m_bShuttingDown || GetWorld() == nullptr)
        {
            return nullptr;
        }

        auto entry = m_PrefabCache.find(path);
        if (entry == m_PrefabCache.end())
        {
            auto scenePrefab = LoadScenePrefab(path);
            if (!scenePrefab.Prefab)
            {
                return nullptr;
            }
            entry = m_PrefabCache.try_emplace(path, std::move(scenePrefab)).first;
        }

        const ScenePrefab& scenePrefab = entry->second;
        const PrefabAsset& prefab = *scenePrefab.Prefab;
        const EntitySubtreeSnapshotNode& root = prefab.GetTree().Root;
        const IClass* rootClass = FindSceneClassByStableId(root.Object.Class);
        PrefabOverrideSet overrides;
        if (!rootClass || root.Alias == InvalidSubtreeSnapshotAliasId ||
            !AddSpawnTransformOverride(overrides, root.Alias, *rootClass, Identity("Position"),
                                       PropertyValue::Create(position)) ||
            !AddSpawnTransformOverride(overrides, root.Alias, *rootClass, Identity("Rotation"),
                                       PropertyValue::Create(rotation)))
        {
            NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' の生成時の位置と回転を設定できません",
                             path.c_str());
            return nullptr;
        }

        PrefabSpawnAliasMap aliases;
        Entity* spawned = GetWorld()->SpawnPrefab(prefab, nullptr, &overrides,
                                                scenePrefab.References.empty() ? nullptr : &aliases);
        if (!spawned)
        {
            return nullptr;
        }

        // LoadIntoWorld と同じ順序で、BeginPlay の後に新しい ObjectId へ張り替える。
        for (const SceneReferenceFixup& fixup : scenePrefab.References)
        {
            const auto ownerEntry = aliases.find(fixup.OwnerAlias);
            Object* owner = nullptr;
            if (ownerEntry != aliases.end())
            {
                owner = fixup.bComponent ? static_cast<Object*>(ownerEntry->second.ComponentPtr)
                                         : static_cast<Object*>(ownerEntry->second.EntityPtr);
            }
            const auto targetEntry = aliases.find(fixup.TargetAlias);
            const Entity* target = targetEntry != aliases.end() ? targetEntry->second.EntityPtr : nullptr;
            if (!owner || !target)
            {
                NORVES_LOG_WARNING("Scripting",
                                   "シーンファイル '%s' の参照プロパティ '%s' の持ち主か参照先が見つからないため張り替えを省略します",
                                   path.c_str(), fixup.Property->GetName().ToString().c_str());
                continue;
            }

            const PropertyValue value = PropertyValue::Create(EntityRefId(target->GetObjectId()));
            if (!fixup.Property->ApplyValue(owner, value))
            {
                NORVES_LOG_WARNING("Scripting", "シーンファイル '%s' の参照プロパティ '%s' の張り替えに失敗しました",
                                   path.c_str(), fixup.Property->GetName().ToString().c_str());
            }
        }
        return spawned;
    }

    Entity* ScriptBindingContext::FindEntityByName(Container::StringView name) const
    {
        if (GetWorld() == nullptr || name.empty())
        {
            return nullptr;
        }

        for (Entity* root : GetWorld()->GetRootEntities())
        {
            if (Entity* found = FindEntityInSubtree(root, name))
            {
                return found;
            }
        }
        return nullptr;
    }

    ScriptBindingContext::ScenePrefab ScriptBindingContext::LoadScenePrefab(const Container::String& path)
    {
        Container::String jsonText;
        {
            const auto stream = NorvesLib::FileStream::FileStream::CreateUnique(
                path, NorvesLib::FileStream::FileMode::Read, NorvesLib::FileStream::FileAccess::Read);
            if (!stream || !stream->IsOpen())
            {
                NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' を開けません", path.c_str());
                return {};
            }
            jsonText = stream->ReadString();
        }

        Scene::SceneDocument document;
        Container::String error;
        if (!Scene::SceneSerializer::TryParseJson(jsonText, document, &error))
        {
            NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' の読み込みに失敗しました: %s",
                             path.c_str(), error.c_str());
            return {};
        }

        Container::VariableArray<EntitySubtreeSnapshot> roots;
        Scene::SceneLoadStats stats;
        if (!Scene::SceneSerializer::ReconcileWithSchema(document, roots, stats))
        {
            NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' のスキーマ照合に失敗しました", path.c_str());
            return {};
        }
        if (roots.empty())
        {
            NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' に生成できるルートがありません", path.c_str());
            return {};
        }
        if (roots.size() > 1)
        {
            NORVES_LOG_WARNING("Scripting", "シーンファイル '%s' の最初のルートだけを生成します", path.c_str());
        }

        if (!m_PrefabRegistry)
        {
            auto registry = Container::MakeUnique<ResourceRegistry>();
            if (!registry->Initialize())
            {
                NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' 用のリソースレジストリを初期化できません",
                                 path.c_str());
                return {};
            }
            m_PrefabRegistry = std::move(registry);
        }

        ScenePrefab scenePrefab;
        scenePrefab.Prefab = m_PrefabRegistry->CreateTransient<PrefabAsset>("ScriptSpawn");
        if (!scenePrefab.Prefab)
        {
            NORVES_LOG_ERROR("Scripting", "シーンファイル '%s' 用の Prefab を作成できません", path.c_str());
            return {};
        }

        // SceneSerializer の照合と同じ条件で、最初に残ったルートの文書上の添字を求める。
        size_t spawnRootIndex = 0;
        const IClass* spawnRootClass = nullptr;
        for (; spawnRootIndex < document.Roots.size(); ++spawnRootIndex)
        {
            const Scene::SceneRootRecord& rootRecord = document.Roots[spawnRootIndex];
            if (rootRecord.FormatVersion != Scene::SceneSerializer::SceneFileFormatVersion)
            {
                continue;
            }
            const IClass* cls = FindSceneRecordClass(rootRecord.Root.Object);
            if (cls && cls->IsChildOf(Entity::StaticClass()))
            {
                spawnRootClass = cls;
                break;
            }
        }

        SceneReferencePlan plan;
        plan.SpawnRootIndex = spawnRootIndex;
        if (spawnRootClass)
        {
            plan.CollectEntity(document.Roots[spawnRootIndex].Root, roots[0].Root, *spawnRootClass);
        }
        else
        {
            plan.bMatchingTree = false;
        }
        if (!plan.bMatchingTree)
        {
            NORVES_LOG_WARNING("Scripting",
                               "シーンファイル '%s' のスキーマ照合後の構造が文書と一致しないため参照の張り替えを省略します",
                               path.c_str());
        }
        else
        {
            if (plan.bHasExternalReferences)
            {
                NORVES_LOG_WARNING("Scripting", "シーンファイル '%s' の別ルートへの参照は参照なしにします", path.c_str());
            }
            for (SceneReferenceFixup fixup : plan.Fixups)
            {
                const auto target = plan.EntityAliases.find(fixup.TargetAlias);
                if (target == plan.EntityAliases.end())
                {
                    NORVES_LOG_WARNING("Scripting", "シーンファイル '%s' の参照プロパティ '%s' の参照先が文書にありません",
                                       path.c_str(), fixup.Property->GetName().ToString().c_str());
                    continue;
                }
                fixup.TargetAlias = target->second;
                scenePrefab.References.push_back(fixup);
            }
        }

        scenePrefab.Prefab->SetTree(std::move(roots[0]));
        return scenePrefab;
    }

    void ScriptBindingContext::ClearPrefabCache()
    {
        m_PrefabCache.clear();
        m_PrefabRegistry.reset();
    }

    size_t ScriptBindingContext::ScenePathHash::operator()(const Container::String& path) const noexcept
    {
        const Container::StringView text(path.c_str());
        return static_cast<size_t>(Fnv1aRaw(text.data(), text.size()));
    }

    void ScriptBindingContext::SetEnvironment(Environment::EnvironmentSystem* environment)
    {
        m_Services.Environment = environment;
    }

    Environment::EnvironmentSystem* ScriptBindingContext::GetEnvironment() const
    {
        return m_Services.Environment;
    }

    void ScriptBindingContext::SetServices(const ScriptRuntimeServices& services)
    {
        m_Services = services;
    }

    NorvesLib::Random::RandomStreamRegistry* ScriptBindingContext::GetRandomStreams() const
    {
        return m_Services.RandomStreams;
    }

    Input::InputSystem* ScriptBindingContext::GetInputSystem() const
    {
        return m_Services.InputSystem;
    }

    Input::InputMapper* ScriptBindingContext::GetInputMapper() const
    {
        return m_Services.InputMapper;
    }

    Scene::SceneQuery* ScriptBindingContext::GetSceneQuery() const
    {
        return m_Services.SceneQuery;
    }

    Engine::TimeSystem* ScriptBindingContext::GetTimeSystem() const
    {
        return m_Services.TimeSystem;
    }

    void ScriptBindingContext::BeginFrame(float deltaSeconds)
    {
        SetFrameDeltaSeconds(deltaSeconds);
        m_NowSeconds += m_FrameDeltaSeconds;
    }

    void ScriptBindingContext::SetFrameDeltaSeconds(float deltaSeconds)
    {
        m_FrameDeltaSeconds = SanitizeDeltaSeconds(deltaSeconds);
    }

    void ScriptBindingContext::EnterFixedStep(float fixedDeltaSeconds)
    {
        m_FixedDeltaSeconds = SanitizeDeltaSeconds(fixedDeltaSeconds);
        ++m_FixedStepDepth;
    }

    void ScriptBindingContext::LeaveFixedStep()
    {
        if (m_FixedStepDepth > 0)
        {
            --m_FixedStepDepth;
        }
    }

    bool ScriptBindingContext::IsInFixedStep() const
    {
        return m_FixedStepDepth > 0;
    }

    float ScriptBindingContext::GetDeltaSeconds() const
    {
        return IsInFixedStep() ? m_FixedDeltaSeconds : m_FrameDeltaSeconds;
    }

    float ScriptBindingContext::GetFixedDeltaSeconds() const
    {
        return m_FixedDeltaSeconds;
    }

    double ScriptBindingContext::GetNowSeconds() const
    {
        return m_NowSeconds;
    }

    float ScriptBindingContext::GetTimeScale() const
    {
        if (m_Services.TimeSystem == nullptr)
        {
            return 1.0f;
        }

        const Engine::FrameTimes& frameTimes = m_Services.TimeSystem->GetFrameTimes();
        return frameTimes.Unscaled > 0.0f ? frameTimes.World / frameTimes.Unscaled : 1.0f;
    }

    void ScriptBindingContext::ResetTime()
    {
        m_FrameDeltaSeconds = 0.0f;
        m_FixedDeltaSeconds = 0.0f;
        m_NowSeconds = 0.0;
        m_FixedStepDepth = 0;
    }

    ScriptEntityRef ScriptBindingContext::MakeEntityRef(Entity* entity)
    {
        if (entity == nullptr || m_World == nullptr || entity->GetWorld() != m_World)
        {
            return {this, 0, 0};
        }

        const uint64_t key = reinterpret_cast<uintptr_t>(entity);
        const auto existing = m_EntityHandleIndices.find(key);
        if (existing != m_EntityHandleIndices.end())
        {
            const uint32_t index = existing->second;
            return {this, index, m_EntityHandles[index].Generation};
        }

        const bool bReuse = !m_FreeEntityHandles.empty();
        const auto count = m_EntityHandles.size();
        if (!bReuse)
        {
            if (count == UINT32_MAX)
            {
                return {this, 0, 0};
            }
            if (count == m_EntityHandles.capacity())
            {
                // 除去通知や表の初期化で確保せずに済むよう、全番号を戻せる容量を先に取る。
                const auto capacity = count + count / 2 + 1;
                m_FreeEntityHandles.reserve(capacity);
                m_EntityHandles.reserve(capacity);
            }
        }

        const uint32_t index = bReuse ? m_FreeEntityHandles.back() : static_cast<uint32_t>(count);
        m_EntityHandleIndices.emplace(key, index);
        if (bReuse)
        {
            m_FreeEntityHandles.pop_back();
        }
        else
        {
            m_EntityHandles.emplace_back();
        }

        EntityHandleEntry& entry = m_EntityHandles[index];
        entry.Target = entity;
        return {this, index, entry.Generation};
    }

    Entity* ScriptBindingContext::ResolveEntity(const ScriptEntityRef& reference) const
    {
        if (reference.Context != this || reference.Generation == 0 ||
            reference.HandleIndex >= m_EntityHandles.size() || m_World == nullptr)
        {
            return nullptr;
        }

        const EntityHandleEntry& entry = m_EntityHandles[reference.HandleIndex];
        Entity* entity = entry.Target;
        if (reference.Generation != entry.Generation || entity == nullptr || entity->GetWorld() != m_World)
        {
            return nullptr;
        }

        // 破棄予約が立った Entity とその子孫は、同期点を待たずに参照の対象から外す。
        for (const Entity* current = entity; current != nullptr; current = current->GetParentEntity())
        {
            if (current->IsPendingDestroy())
            {
                return nullptr;
            }
        }
        return entity;
    }

    void ScriptBindingContext::OnEntityRemoved(Entity& entity)
    {
        const auto existing = m_EntityHandleIndices.find(reinterpret_cast<uintptr_t>(&entity));
        if (existing == m_EntityHandleIndices.end())
        {
            return;
        }

        const uint32_t index = existing->second;
        EntityHandleEntry& entry = m_EntityHandles[index];
        entry.Generation = AdvanceGeneration(entry.Generation);
        entry.Target = nullptr;
        m_EntityHandleIndices.erase(existing);
        m_FreeEntityHandles.push_back(index);
    }

    void ScriptBindingContext::ClearEntityHandles()
    {
        m_EntityHandleIndices.clear();
        m_FreeEntityHandles.clear();
        for (uint32_t index = 0; index < m_EntityHandles.size(); ++index)
        {
            EntityHandleEntry& entry = m_EntityHandles[index];
            entry.Generation = AdvanceGeneration(entry.Generation);
            entry.Target = nullptr;
            m_FreeEntityHandles.push_back(index);
        }
    }

    void ScriptBindingContext::HandleEntityRemoved(void* user, Entity& entity)
    {
        static_cast<ScriptBindingContext*>(user)->OnEntityRemoved(entity);
    }

    void ScriptBindingContext::AttachToEngine(asIScriptEngine& engine)
    {
        engine.SetUserData(this, kScriptBindingContextUserDataType);
    }

    void ScriptBindingContext::DetachFromEngine(asIScriptEngine& engine)
    {
        engine.SetUserData(nullptr, kScriptBindingContextUserDataType);
    }

    ScriptBindingContext* ScriptBindingContext::FromActiveContext()
    {
        asIScriptContext* context = asGetActiveContext();
        if (context == nullptr)
        {
            return nullptr;
        }

        return FromPointer(context->GetEngine()->GetUserData(kScriptBindingContextUserDataType));
    }

    ScriptBindingContext* ScriptBindingContext::FromPointer(void* context)
    {
        return static_cast<ScriptBindingContext*>(context);
    }

    bool RegisterScriptEventBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        using Kind = EScriptEventKind;
        if (!registry.SetDefaultNamespace("") ||
            !registry.RegisterEnum("EventKind") ||
            !registry.RegisterEnumValue("EventKind", "AnimationEvent", static_cast<int>(Kind::AnimationEvent)) ||
            !registry.RegisterEnumValue("EventKind", "SocketAttached", static_cast<int>(Kind::SocketAttached)) ||
            !registry.RegisterEnumValue("EventKind", "SocketDetached", static_cast<int>(Kind::SocketDetached)) ||
            !registry.RegisterEnumValue("EventKind", "Hit", static_cast<int>(Kind::Hit)) ||
            !registry.RegisterEnumValue("EventKind", "OverlapBegin", static_cast<int>(Kind::OverlapBegin)) ||
            !registry.RegisterEnumValue("EventKind", "OverlapEnd", static_cast<int>(Kind::OverlapEnd)) ||
            !registry.RegisterObjectType("ScriptEvent", sizeof(ScriptEventValue), asOBJ_VALUE | asOBJ_APP_CLASS_CDAK) ||
            !registry.RegisterObjectBehaviour("ScriptEvent", asBEHAVE_CONSTRUCT, "void f()",
                                              asFUNCTION(ConstructScriptEvent), asCALL_CDECL_OBJLAST) ||
            !registry.RegisterObjectBehaviour("ScriptEvent", asBEHAVE_CONSTRUCT, "void f(const ScriptEvent &in)",
                                              asFUNCTION(CopyConstructScriptEvent), asCALL_CDECL_OBJLAST) ||
            !registry.RegisterObjectBehaviour("ScriptEvent", asBEHAVE_DESTRUCT, "void f()",
                                              asFUNCTION(DestroyScriptEvent), asCALL_CDECL_OBJLAST) ||
            !registry.RegisterObjectMethod("ScriptEvent", "ScriptEvent &opAssign(const ScriptEvent &in)",
                                           asFUNCTION(AssignScriptEvent), asCALL_CDECL_OBJLAST) ||
            !registry.RegisterObjectProperty("ScriptEvent", "EventKind kind", asOFFSET(ScriptEventValue, kind)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "EntityRef self", asOFFSET(ScriptEventValue, self)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "EntityRef other", asOFFSET(ScriptEventValue, other)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "Vector3 point", asOFFSET(ScriptEventValue, point)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "Vector3 normal", asOFFSET(ScriptEventValue, normal)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "float value", asOFFSET(ScriptEventValue, value)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "int intValue", asOFFSET(ScriptEventValue, intValue)) ||
            !registry.RegisterObjectProperty("ScriptEvent", "string name", asOFFSET(ScriptEventValue, name)) ||
            !registry.RegisterFuncdef("void EventCallback(const ScriptEvent &in)") ||
            !registry.SetDefaultNamespace("Events"))
        {
            return false;
        }

        const bool bRegistered = registry.RegisterGlobalFunction("bool Unsubscribe(uint64 id)",
                                                                asFUNCTION(UnsubscribeEvent), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting

namespace NorvesLib::Core
{
    IScriptEventSink* IScriptEventSink::FromActiveScript()
    {
        Scripting::ScriptBindingContext* context = Scripting::ScriptBindingContext::FromActiveContext();
        return context != nullptr && !context->IsShuttingDown() ? context : nullptr;
    }
} // namespace NorvesLib::Core
