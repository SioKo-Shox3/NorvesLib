#include "Cinematic/ICinematicModule.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        constexpr const char* kCinematicModuleName = "NorvesCinematicModule";

        class CinematicModule final : public ICinematicModule
        {
        public:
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

            bool Initialize() override { return true; }
            void Shutdown() override { m_CameraDirector.Reset(); }

            CameraDirector& GetCameraDirector() override { return m_CameraDirector; }

        private:
            CameraDirector m_CameraDirector;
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

    ICinematicModule* FindCinematicModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<ICinematicModule*>(registry.FindModule(Core::Identity(kCinematicModuleName)));
    }
}
