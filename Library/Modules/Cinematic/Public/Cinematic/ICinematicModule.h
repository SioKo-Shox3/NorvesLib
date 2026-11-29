#pragma once

#include "Cinematic/CameraDirector.h"
#include "Cinematic/PostProcessLayers.h"
#include "Container/PointerTypes.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::Cinematic
{
    /// カメラ演出を管理するモジュールの公開インターフェース。
    class ICinematicModule : public Core::Module::IModule
    {
    public:
        virtual ~ICinematicModule() = default;
        virtual CameraDirector& GetCameraDirector() = 0;
        virtual PostProcessLayers& GetPostProcessLayers() = 0;
    };

    [[nodiscard]] Core::Container::TUniquePtr<ICinematicModule> CreateCinematicModule();
    ICinematicModule* RegisterCinematicModule(Core::Module::ModuleRegistry& registry);
    ICinematicModule* FindCinematicModule(Core::Module::ModuleRegistry& registry);
}
