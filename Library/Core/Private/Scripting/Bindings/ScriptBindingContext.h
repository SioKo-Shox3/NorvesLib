// スクリプトの束縛で使う参照型、解決の文脈、登録の入口を宣言する。
#pragma once

#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "Scripting/ScriptRuntime.h"

#include <cstdint>

class asIScriptEngine;

namespace NorvesLib::Core
{
    class Entity;
    class IScriptBindingRegistry;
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

    class ScriptBindingContext
    {
    public:
        ScriptBindingContext() = default;
        ~ScriptBindingContext();
        ScriptBindingContext(const ScriptBindingContext&) = delete;
        ScriptBindingContext& operator=(const ScriptBindingContext&) = delete;

        void SetWorld(World* world);
        World* GetWorld() const;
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

        void AttachToEngine(asIScriptEngine& engine);
        void DetachFromEngine(asIScriptEngine& engine);
        static ScriptBindingContext* FromActiveContext();
        static ScriptBindingContext* FromPointer(void* context);

    private:
        struct EntityHandleEntry
        {
            Entity* Target = nullptr;
            uint32_t Generation = 1;
        };

        static void HandleEntityRemoved(void* user, Entity& entity);

        World* m_World = nullptr;
        ScriptRuntimeServices m_Services;
        float m_FrameDeltaSeconds = 0.0f;
        float m_FixedDeltaSeconds = 0.0f;
        double m_NowSeconds = 0.0;
        uint32_t m_FixedStepDepth = 0;
        Container::VariableArray<EntityHandleEntry> m_EntityHandles;
        Container::VariableArray<uint32_t> m_FreeEntityHandles;
        Container::UnorderedMap<uint64_t, uint32_t> m_EntityHandleIndices;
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
} // namespace NorvesLib::Core::Scripting
