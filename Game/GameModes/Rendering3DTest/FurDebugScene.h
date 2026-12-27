// 円筒を左右に振り、毛の動きと距離による殻数の変化を見られるようにする。
#pragma once

#include "Core/Public/Asset/AssetBinding.h"
#include "Core/Public/Delegate/Delegate.h"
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
        class SkinnedMeshComponent;
    }
    namespace Rendering
    {
        class RenderWorld;
    }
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
                     const NorvesLib::Core::SkeletalAssetRef& skinPath);
        void Tick(float deltaTime, const NorvesLib::Core::Engine::DeterministicCapture& capture);
        bool IsLoading() const
        {
            return m_bMaterialPending || (m_SkinId != 0 && m_SkinBinding.IsPending());
        }
        static NorvesLib::Math::Vector3 GetCenter();
        void Stop();

    private:
        void PrepareSkin(NorvesLib::Core::GameMode::GameModeContext& ctx,
                         const NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Asset::AssetSystem>& assets,
                         const NorvesLib::Core::SkeletalAssetRef& skinPath, NorvesLib::Core::Rendering::MaterialHandle fallback);
        NorvesLib::Core::Component::SkinnedMeshComponent* FindSkin() const;
        void UpdateSkin(NorvesLib::Core::Component::SkinnedMeshComponent& skin);
        void StopSkin();
        void UpdateMaterial(NorvesLib::Core::Component::SkinnedMeshComponent& skin);

        NorvesLib::Core::World* m_World = nullptr;
        NorvesLib::Core::Rendering::RenderWorld* m_RenderWorld = nullptr;
        NorvesLib::Core::Rendering::WindParameters m_PreviousWind;
        NorvesLib::Core::Rendering::FurMaterialAsset m_Material;
        NorvesLib::Core::Asset::AssetBinding m_SkinBinding;
        uint64_t m_SkinId = 0;
        uint64_t m_CylinderId = 0;
        uint32_t m_FixedShellCount = 0;
        bool m_bMaterialPending = false;
        double m_Seconds = 0.0;
    };
}
