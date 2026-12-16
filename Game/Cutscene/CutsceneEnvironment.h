// カットシーンの環境トラックに合わせて気象の上書きを管理する。
#pragma once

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
    /// GameThread 専用。再生ごとに異なる識別子で環境の上書きの層を管理する。
    class CutsceneEnvironment final
    {
    public:
        explicit CutsceneEnvironment(NorvesLib::Core::Engine::Engine& engine);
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
        const NorvesLib::Core::Environment::EnvironmentOverrideScope m_Scope;
        bool m_bPushed = false;
#if NORVES_ENABLE_LOGGING
        bool m_bWarnedDisabled = false;
        bool m_bWarnedPushFailed = false;
#endif
    };
} // namespace Game::Cutscene
