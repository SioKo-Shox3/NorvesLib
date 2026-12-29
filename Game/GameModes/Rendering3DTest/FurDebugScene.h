// 円筒を左右に振り、毛の動きと距離による殻数の変化を見られるようにする。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Delegate/Delegate.h"
#include "Core/Public/Rendering/FurCoatDynamics.h"
#include "Core/Public/Rendering/FurMaterialAsset.h"
#include "Core/Public/Rendering/MaterialTypes.h"
#include "Core/Public/Rendering/Wind.h"

namespace NorvesLib::Core
{
    class World;
    namespace Engine
    {
        class DeterministicCapture;
    }
    namespace GameMode
    {
        struct GameModeContext;
    }
    namespace Component
    {
        class FurCoatComponent;
        class SkinnedMeshComponent;
    }
    namespace Rendering
    {
        class RenderWorld;
    }
}

namespace NorvesLib::Debug
{
    class TuningGroup;
}

namespace Game::GameModes
{
    class FurDebugScene
    {
    public:
        using AssetSystemGetter = NorvesLib::Core::Delegate<
            NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Asset::AssetSystem>>;

        ~FurDebugScene();
        bool Prepare(NorvesLib::Core::GameMode::GameModeContext& ctx, const AssetSystemGetter& getAssets,
                     NorvesLib::Core::Rendering::MaterialHandle fallback, uint32_t fixedShellCount,
                     float initialWetness);
#if NORVES_BUILD_DEVELOPMENT
        void ScheduleCoatShake(float atSeconds);
#endif
        NorvesLib::Core::Component::FurCoatComponent* GetCylinderCoat() const;
        bool IsRainShelterOverCylinder() const;
        void SetRainShelterOverCylinder(bool bOverCylinder);
        void Tick(double worldDeltaSeconds, const NorvesLib::Core::Engine::DeterministicCapture& capture);
        bool IsLoading() const
        {
            return m_bMaterialPending;
        }
        static NorvesLib::Math::Vector3 GetCenter();
        void Stop();

    private:
        void UpdateMaterial(NorvesLib::Core::Component::SkinnedMeshComponent& skin);

        void RegisterCoatTuning(const NorvesLib::Core::Component::FurCoatComponent& coat);
        void UnregisterTuning();
#if NORVES_BUILD_DEVELOPMENT
        void RegisterMaterialTuning();
        void SyncMaterialTuning();

        NorvesLib::Debug::TuningGroup* m_MaterialGroup = nullptr;
        NorvesLib::Core::Rendering::FurParams m_MaterialValues;
        NorvesLib::Math::Vector3 m_UndercoatColor;
#endif
        NorvesLib::Debug::TuningGroup* m_CoatGroup = nullptr;
        NorvesLib::Core::Rendering::FurCoatDynamicsParams m_CoatValues;

        NorvesLib::Core::World* m_World = nullptr;
        NorvesLib::Core::Rendering::RenderWorld* m_RenderWorld = nullptr;
        NorvesLib::Core::Rendering::WindParameters m_PreviousWind;
        NorvesLib::Core::Rendering::FurMaterialAsset m_Material;
        uint64_t m_CylinderId = 0;
        uint64_t m_RainShelterId = 0;
        uint32_t m_FixedShellCount = 0;
        bool m_bMaterialPending = false;
        double m_Seconds = 0.0;
#if NORVES_BUILD_DEVELOPMENT
        float m_ShakeAtSeconds = -1.0f;
        double m_NextWetnessLogSeconds = 0.0;
        bool m_bWasShaking = false;
#endif
    };
}
