// スクリプトの束縛で使う参照型、解決の文脈、登録の入口を宣言する。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "Math/MathForward.h"
#include "Scripting/Bindings/ScriptMathTypes.h"
#include "Scripting/ScriptEventBridge.h"
#include "Scripting/ScriptRuntime.h"

#include <cstdint>
#include <string>

class asIScriptContext;
class asIScriptEngine;

namespace NorvesLib::Core
{
    class ClassProperty;
    class Entity;
    class IScriptBindingRegistry;
    class PrefabAsset;
    class ResourceRegistry;
}

namespace NorvesLib::Core::Scripting
{
    struct ScriptEntityRef
    {
        void* Context;
        uint32_t HandleIndex;
        uint32_t Generation;
    };

    struct ScriptEnvironmentRef
    {
        void* Context;
    };

    /// キューにはエンジンの値を持ち、配送時にスクリプトの値へ変換する。
    struct PendingScriptEvent
    {
        uint64_t SubscriptionId;
        EScriptEventKind Kind;
        ScriptEntityRef Self;
        ScriptEntityRef Other;
        Math::Vector3 Point;
        Math::Vector3 Normal;
        float Value;
        int32_t IntValue;
        Container::String Name;
    };

    /// AngelScript の enum は 32 ビットで、string はアドオンと同じ型を使う。
    struct ScriptEventValue
    {
        int32_t kind = static_cast<int32_t>(EScriptEventKind::AnimationEvent);
        ScriptEntityRef self{};
        ScriptEntityRef other{};
        ScriptVector3 point{};
        ScriptVector3 normal{};
        float value = 0.0f;
        int32_t intValue = 0;
        std::string name;
    };

    class ScriptBindingContext final : public IScriptEventSink
    {
    public:
        ScriptBindingContext();
        ~ScriptBindingContext();
        ScriptBindingContext(const ScriptBindingContext&) = delete;
        ScriptBindingContext& operator=(const ScriptBindingContext&) = delete;

        void SetWorld(World* world);
        World* GetWorld() const;
        /// Runtime の後始末に合わせて、生成の受け付けを切り替える。
        void SetShuttingDown(bool bShuttingDown);
        /// Runtime が後始末の途中なら true を返す。
        bool IsShuttingDown() const;

        /// 実行の間だけ束縛を設定し、入れ子から戻ると前の束縛を復元する。
        class CurrentBindingScope
        {
        public:
            CurrentBindingScope(ScriptBindingContext& context, asIScriptContext& scriptContext,
                                const ScriptBindingHandle& binding);
            ~CurrentBindingScope();
            CurrentBindingScope(const CurrentBindingScope&) = delete;
            CurrentBindingScope& operator=(const CurrentBindingScope&) = delete;

        private:
            friend class ScriptBindingContext;
            ScriptBindingContext& m_Context;
            asIScriptContext& m_ScriptContext;
            ScriptBindingHandle m_Binding;
            CurrentBindingScope* m_Previous;
        };

        struct EventSubscription
        {
            asIScriptFunction* Callback = nullptr;
            IScriptEventSource* Source = nullptr;
            ScriptBindingHandle Owner;
            uint32_t Generation = 0;
        };

        uint64_t AddSubscription(asIScriptFunction* callback, IScriptEventSource* source) override;
        bool RemoveSubscription(uint64_t subscriptionId) override;
        bool EnqueueEvent(uint64_t subscriptionId, const ScriptEventPayload& payload) override;
        Entity* ResolveEntityRef(const void* scriptEntityRef) const override;
        const EventSubscription* FindSubscription(uint64_t subscriptionId) const;
        void RemoveSubscriptionsOwnedBy(uint32_t slotIndex);
        void RemoveAllSubscriptions();
        void PollEventSources();
        Container::VariableArray<PendingScriptEvent> TakePendingEvents();
        void ClearPendingEvents();
        static bool EnsureEventDeliverySystem(World& world);

        void SetEnvironment(Environment::EnvironmentSystem* environment);
        Environment::EnvironmentSystem* GetEnvironment() const;

        /// 気象を含む借用先をまとめて差し替える。各取得関数は nullptr を返し得る。
        void SetServices(const ScriptRuntimeServices& services);
        NorvesLib::Random::RandomStreamRegistry* GetRandomStreams() const;
        Input::InputSystem* GetInputSystem() const;
        Input::InputMapper* GetInputMapper() const;
        Scene::SceneQuery* GetSceneQuery() const;
        Engine::TimeSystem* GetTimeSystem() const;

        /// GameThread でフレームの長さを記録し、経過時間に加算する。
        void BeginFrame(float deltaSeconds);
        void SetFrameDeltaSeconds(float deltaSeconds);
        void EnterFixedStep(float fixedDeltaSeconds);
        void LeaveFixedStep();
        bool IsInFixedStep() const;
        float GetDeltaSeconds() const;
        float GetFixedDeltaSeconds() const;
        double GetNowSeconds() const;
        float GetTimeScale() const;
        void ResetTime();

        /// 文脈の World に属する Entity の参照を作る。同じ Entity には同じ番号を使う。
        ScriptEntityRef MakeEntityRef(Entity* entity);
        /// 参照を解決する。Entity やその祖先に破棄予約があれば無効とする。
        Entity* ResolveEntity(const ScriptEntityRef& reference) const;
        /// World から除かれた Entity の参照を無効にし、その番号を再利用できるようにする。
        void OnEntityRemoved(Entity& entity);
        /// 発行済みの参照をすべて無効にし、全番号を再利用できるようにする。
        void ClearEntityHandles();

        /// シーンファイルの最初のルートを、指定された位置と回転で生成する。
        Entity* SpawnSceneFile(const Container::String& path, const Math::Vector3& position,
                               const Math::Quaternion& rotation);
        /// 破棄予約の部分木を除き、名前が一致する最初の Entity を返す。
        Entity* FindEntityByName(Container::StringView name) const;

        void AttachToEngine(asIScriptEngine& engine);
        void DetachFromEngine(asIScriptEngine& engine);
        static ScriptBindingContext* FromActiveContext();
        static ScriptBindingContext* FromPointer(void* context);

        /// 今実行中のスクリプトの束縛を返す。束縛の外・入れ子の呼び出し・VM が借りたコンテキストでは無効なハンドル
        ScriptBindingHandle GetCurrentBinding() const;

    private:
        static uint64_t MakeSubscriptionId(uint32_t index, uint32_t generation);

        struct EntityHandleEntry
        {
            Entity* Target = nullptr;
            uint32_t Generation = 1;
        };

        struct ScenePathHash
        {
            size_t operator()(const Container::String& path) const noexcept;
        };

        struct SceneReferenceFixup
        {
            uint64_t OwnerAlias;
            uint64_t TargetAlias;
            const ClassProperty* Property;
            bool bComponent;
        };

        struct ScenePrefab
        {
            Container::TSharedPtr<PrefabAsset> Prefab;
            Container::VariableArray<SceneReferenceFixup> References;
        };

        struct SceneReferencePlan;

        static void HandleEntityRemoved(void* user, Entity& entity);
        ScenePrefab LoadScenePrefab(const Container::String& path);
        void ClearPrefabCache();

        World* m_World = nullptr;
        bool m_bShuttingDown = false;
        CurrentBindingScope* m_CurrentBinding = nullptr;
        Container::VariableArray<EventSubscription> m_EventSubscriptions;
        Container::VariableArray<PendingScriptEvent> m_PendingEvents;
        uint64_t m_DroppedEventCount = 0;
        ScriptRuntimeServices m_Services;
        float m_FrameDeltaSeconds = 0.0f;
        float m_FixedDeltaSeconds = 0.0f;
        double m_NowSeconds = 0.0;
        uint32_t m_FixedStepDepth = 0;
        Container::VariableArray<EntityHandleEntry> m_EntityHandles;
        Container::VariableArray<uint32_t> m_FreeEntityHandles;
        Container::UnorderedMap<uint64_t, uint32_t> m_EntityHandleIndices;
        Container::TUniquePtr<ResourceRegistry> m_PrefabRegistry;
        Container::UnorderedMap<Container::String, ScenePrefab, ScenePathHash> m_PrefabCache;
    };

    /// 生存中だけ固定ステップの印を立てる。
    struct ScriptFixedStepScope
    {
        ScriptFixedStepScope(ScriptBindingContext& context, float fixedDeltaSeconds)
            : m_Context(context)
        {
            m_Context.EnterFixedStep(fixedDeltaSeconds);
        }

        ~ScriptFixedStepScope()
        {
            m_Context.LeaveFixedStep();
        }

        ScriptFixedStepScope(const ScriptFixedStepScope&) = delete;
        ScriptFixedStepScope& operator=(const ScriptFixedStepScope&) = delete;

    private:
        ScriptBindingContext& m_Context;
    };

    bool RegisterScriptCoreBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptMathBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptEntityBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptInputBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptQueryBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptEventBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
    bool RegisterScriptGameplayEventBindings(IScriptBindingRegistry& registry, ScriptBindingContext& context);
} // namespace NorvesLib::Core::Scripting
