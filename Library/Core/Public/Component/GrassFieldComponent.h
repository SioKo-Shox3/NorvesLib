// クック済み草原を読み、所有者の World で再生中だけ草の場を登録する。
// 地形の高さ場を見張り、切り替わるたびに草の場の描画データへ載せる。
#pragma once

#include "Component.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Core::Rendering::Terrain
{
    class TerrainHeightField;
}

namespace NorvesLib::Core::Vegetation
{
    class GrassField;
    class TerrainGroundHeightSource;
}

namespace NorvesLib::Core::Component
{
    class GrassFieldComponent : public Component
    {
        REFLECTION_CLASS(GrassFieldComponent, Component)

    public:
        GrassFieldComponent();
        explicit GrassFieldComponent(const FieldInitializer* initializer);
        explicit GrassFieldComponent(const IUnknown* sourceObject);
        ~GrassFieldComponent() override;

        void BeginPlay() override;
        void EndPlay() override;

        void SetCookedFieldPath(const Container::String& path) { getCookedFieldPath() = path; }
        Container::String GetCookedFieldPath() { return getCookedFieldPath(); }
        void SetSpeciesTablePath(const Container::String& path) { getSpeciesTablePath() = path; }
        Container::String GetSpeciesTablePath() { return getSpeciesTablePath(); }
        void SetUseTerrainGround(bool bUse) { getbUseTerrainGround() = bUse; }
        bool GetUseTerrainGround() { return getbUseTerrainGround(); }

        PROPERTY(Container::String, CookedFieldPath)
        PROPERTY(Container::String, SpeciesTablePath)
        PROPERTY(bool, bUseTerrainGround)

    private:
        void SetDefaults();
        void FollowTerrainHeightField();

        // 場が借用する地面を先に宣言し、場より後に破棄する。
        Container::TUniquePtr<Vegetation::TerrainGroundHeightSource> m_GroundSource;
        Container::TUniquePtr<Vegetation::GrassField> m_Field;
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> m_GroundHeightField;
        float m_GroundQueryX = 0.0f;
        float m_GroundQueryZ = 0.0f;
        Engine::Engine* m_RegisteredEngine = nullptr;
        // 解除のログが登録した草原を指すよう、登録に使ったパスを持つ。
        Container::String m_RegisteredFieldPath;
    };
} // namespace NorvesLib::Core::Component
