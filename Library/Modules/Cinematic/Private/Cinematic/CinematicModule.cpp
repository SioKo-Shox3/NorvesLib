#include "Cinematic/ICinematicModule.h"

#include "Cinematic/CutsceneScriptBindings.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeStateMachine.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        class CinematicModule final : public ICinematicModule
        {
        public:
            CinematicModule()
            {
                m_CameraDirector.SetPostProcessLayers(&m_PostProcessLayers);
            }

            Core::Identity GetModuleId() const override
            {
                return Core::Identity(kCinematicModuleName);
            }

            const char* GetName() const override
            {
                return kCinematicModuleName;
            }

            bool Install(Core::Engine::Engine& engine) override
            {
                m_Engine = &engine;
                return true;
            }

            void RegisterScriptBindings(Core::IScriptBindingRegistry& registry) override
            {
                m_ScriptBindingState.Registry = &m_CutscenePlayback;
                m_ScriptBindingState.Engine = m_Engine;
                RegisterCutsceneScriptBindings(registry, m_ScriptBindingState);
            }

            bool Initialize() override { return true; }

            void Tick(float deltaTime) override
            {
                (void)deltaTime;
                const auto* stateMachine = GetGameModeStateMachine();
                if (!stateMachine)
                {
                    return;
                }

                if (stateMachine->HasPendingTransitions())
                {
                    m_CutscenePlayback.MarkPendingRequests();
                    return;
                }

                // 待ち行列が空なら、開始待ちの要求は Push の処理で Enter まで届かなかったと判断する。
                m_CutscenePlayback.AbortPendingRequests();
            }

            void LateTick(float deltaTime) override
            {
                (void)deltaTime;
                if (GetGameModeStateMachine())
                {
                    // PostLateTick はワールドが進むフレームだけ走り、先に PreSimulation で遷移をすべて処理する。
                    // 前の PostUpdate で印を付けた要求がまだ開始待ちなら、Push でモードが作られなかった。
                    m_CutscenePlayback.AbortMarkedPendingRequests();
                }
            }

            void Shutdown() override
            {
                m_ScriptBindingState = {};
                m_CutscenePlayback.Reset();
                m_CameraDirector.Reset();
                m_PostProcessLayers.Reset();
            }

            CameraDirector& GetCameraDirector() override { return m_CameraDirector; }
            PostProcessLayers& GetPostProcessLayers() override { return m_PostProcessLayers; }
            CutscenePlaybackRegistry& GetCutscenePlayback() override { return m_CutscenePlayback; }

        private:
            const Core::GameMode::GameModeStateMachine* GetGameModeStateMachine() const
            {
                return m_Engine ? dynamic_cast<const Core::GameMode::GameModeStateMachine*>(m_Engine->GetGameModeStateMachine()) : nullptr;
            }

            PostProcessLayers m_PostProcessLayers;
            CameraDirector m_CameraDirector;
            CutscenePlaybackRegistry m_CutscenePlayback;
            CutsceneScriptBindingState m_ScriptBindingState;
            Core::Engine::Engine* m_Engine = nullptr;
        };
    }

    Core::Container::TUniquePtr<ICinematicModule> CreateCinematicModule()
    {
        return Core::Container::MakeUnique<CinematicModule>();
    }

    ICinematicModule* RegisterCinematicModule(Core::Module::ModuleRegistry& registry)
    {
        if (ICinematicModule* existing = FindCinematicModule(registry))
        {
            return existing;
        }
        return dynamic_cast<ICinematicModule*>(registry.Register(CreateCinematicModule()));
    }
}
