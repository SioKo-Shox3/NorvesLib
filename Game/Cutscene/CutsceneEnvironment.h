// カットシーンの環境トラックに合わせて気象の上書きを管理する。
#pragma once

#include "Container/UnorderedSet.h"
#include "Debug/DebugConfig.h"
#include "Environment/EnvironmentSystem.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Modules::Cinematic
{
    struct EvaluatedEnv;
}

namespace Game::Cutscene
{
    /// 同じ Bridge を使う各ホストが環境の上書きに借りている識別子を記録する。
    class CutsceneEnvironmentScopes final
    {
    public:
        CutsceneEnvironmentScopes() = default;
        CutsceneEnvironmentScopes(const CutsceneEnvironmentScopes&) = delete;
        CutsceneEnvironmentScopes& operator=(const CutsceneEnvironmentScopes&) = delete;

    private:
        friend class CutsceneEnvironment;
        using Scope = NorvesLib::Core::Environment::EnvironmentOverrideScope;

        [[nodiscard]] Scope Acquire();
        void Release(Scope scope);

        NorvesLib::Core::Container::UnorderedSet<Scope> m_InUse;
        uint32_t m_NextNumber = 0;
    };

    /// GameThread 専用。生成時に前回割り当てた番号の次から順に空きを探し、識別子を一つ借りる。
    /// 空きがなければ環境トラックを適用しない。Clear で層を外しても識別子は保持する。
    /// 破棄時に層を外してから識別子を返すため、識別子を管理する GameCutsceneBridge より先に破棄する。
    class CutsceneEnvironment final
    {
    public:
        CutsceneEnvironment(NorvesLib::Core::Engine::Engine& engine, CutsceneEnvironmentScopes& scopes);
        ~CutsceneEnvironment();
        CutsceneEnvironment(const CutsceneEnvironment&) = delete;
        CutsceneEnvironment& operator=(const CutsceneEnvironment&) = delete;

        /// 毎フレーム、評価した環境をカットシーン用の上書きの層へ書く。
        /// 時刻だけを上書きしても、太陽の位置や天候の予定表は変わらない。
        void Apply(const NorvesLib::Modules::Cinematic::EvaluatedEnv& env);

        /// 上書きの層を外す。すでに外れていれば何もしない。
        void Clear();

    private:
        NorvesLib::Core::Engine::Engine& m_Engine;
        CutsceneEnvironmentScopes& m_Scopes;
        const NorvesLib::Core::Environment::EnvironmentOverrideScope m_Scope;
        bool m_bPushed = false;
#if NORVES_ENABLE_LOGGING
        bool m_bWarnedDisabled = false;
        bool m_bWarnedPushFailed = false;
#endif
    };
} // namespace Game::Cutscene
