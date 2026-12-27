#pragma once

#include "Cinematic/CameraDirector.h"
#include "Cinematic/CutscenePlaybackRegistry.h"
#include "Cinematic/PostProcessLayers.h"
#include "Container/PointerTypes.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::Cinematic
{
    inline constexpr const char* kCinematicModuleName = "NorvesCinematicModule";

    /// カメラ演出とカットシーンの再生を管理するモジュールの公開インターフェース。
    class ICinematicModule : public Core::Module::IModule
    {
    public:
        virtual ~ICinematicModule() = default;
        virtual CameraDirector& GetCameraDirector() = 0;
        virtual PostProcessLayers& GetPostProcessLayers() = 0;
        virtual CutscenePlaybackRegistry& GetCutscenePlayback() = 0;
    };

    [[nodiscard]] Core::Container::TUniquePtr<ICinematicModule> CreateCinematicModule();
    ICinematicModule* RegisterCinematicModule(Core::Module::ModuleRegistry& registry);

    inline ICinematicModule* FindCinematicModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<ICinematicModule*>(registry.FindModule(Core::Identity(kCinematicModuleName)));
    }
}
