// 草の場と踏み倒しの形を調整する。登録簿が借りる値は退場時の解除まで保持する。
#pragma once

#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Debug/DebugConfig.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Vegetation/GrassSpecies.h"

namespace NorvesLib::Core::Vegetation
{
    class GrassField;
} // 名前空間 NorvesLib::Core::Vegetation
#endif

namespace NorvesLib::Debug
{
    class TuningGroup;
} // 名前空間 NorvesLib::Debug

namespace NorvesLib::Core::Component
{
    class GrassFieldComponent;
    class WorldFieldInteractorComponent;
} // 名前空間 NorvesLib::Core::Component

namespace Game::Debug
{
    class GrassTuning final
    {
    public:
        GrassTuning() = default;
        GrassTuning(const GrassTuning&) = delete;
        GrassTuning& operator=(const GrassTuning&) = delete;

        void Register(NorvesLib::Core::Component::GrassFieldComponent& field,
                      NorvesLib::Core::Component::WorldFieldInteractorComponent* interactor);
        void Unregister();

    private:
        struct Trample
        {
            float WideRadiusMeters = 0.0f;
            float NarrowRadiusMeters = 0.0f;
            float Strength = 0.0f;
        };

        void RegisterTrample(NorvesLib::Core::Component::WorldFieldInteractorComponent& interactor);
        Trample m_Trample;
        Trample m_AppliedTrample;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Debug::TuningGroup*> m_Groups;

#if NORVES_BUILD_DEVELOPMENT
        void RegisterSpecies(NorvesLib::Core::Component::GrassFieldComponent& component);
        void RestoreSpecies();
        bool ApplySpecies(bool bDryness, const NorvesLib::Core::Vegetation::GrassSpeciesTable* reloaded = nullptr);

        NorvesLib::Core::Vegetation::GrassField* m_Field = nullptr;
        NorvesLib::Core::Vegetation::GrassSpeciesTable m_AppliedSpecies;
        NorvesLib::Core::Vegetation::GrassDrynessResponse m_CommonDryness;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Vegetation::GrassSpecies> m_Species;
#endif
    };
} // 名前空間 Game::Debug
