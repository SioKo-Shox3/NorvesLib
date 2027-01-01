// クック済み草原を読み、所有者の World で再生中だけ草の場を登録する。
// 地形の高さ場に追従し、植生の草の割合を密度と丈に反映する。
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
    struct GrassChunkUpdate;
    class GrassField;
    class GrassVegetationApplier;
    struct GrassVegetationView;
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

        // 1 フレームに割合を反映するチャンク数。0 は上限なし。
        void SetMaxVegetationChunksPerFrame(uint32_t count)
        {
            getMaxVegetationChunksPerFrame() = count;
        }
        uint32_t GetMaxVegetationChunksPerFrame()
        {
            return getMaxVegetationChunksPerFrame();
        }

        // 見えていないチャンクから先に更新する。
        void SetHiddenVegetationChunksFirst(bool bHiddenFirst)
        {
            getbHiddenVegetationChunksFirst() = bHiddenFirst;
        }
        bool GetHiddenVegetationChunksFirst()
        {
            return getbHiddenVegetationChunksFirst();
        }

        // 登録中のチャンクの出し入れにはこの関数を使う。追加時に今の草の割合を掛ける。
        // GrassField::SetChunk や GrassField::RemoveChunk で直接変更すると、
        // 次に割合が変わったときに控えの画素で上書きされる。
        bool SetBakedChunks(Container::Span<const Vegetation::GrassChunkUpdate> updates);

        PROPERTY(Container::String, CookedFieldPath)
        PROPERTY(Container::String, SpeciesTablePath)
        PROPERTY(bool, bUseTerrainGround)
        PROPERTY(uint32_t, MaxVegetationChunksPerFrame)
        PROPERTY(bool, bHiddenVegetationChunksFirst)

    private:
        void SetDefaults();
        bool IsFieldRegistered() const;
        void UpdateGrassField();
        bool FollowTerrainHeightField();
        bool BuildVegetationView(Vegetation::GrassVegetationView& outView);

        // 場が借用する地面を先に宣言し、場より後に破棄する。
        Container::TUniquePtr<Vegetation::TerrainGroundHeightSource> m_GroundSource;
        Container::TUniquePtr<Vegetation::GrassField> m_Field;
        // 場を借用するため、場より先に破棄する。
        Container::TUniquePtr<Vegetation::GrassVegetationApplier> m_VegetationApplier;
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> m_GroundHeightField;
        float m_GroundQueryX = 0.0f;
        float m_GroundQueryZ = 0.0f;
        Engine::Engine* m_RegisteredEngine = nullptr;
        // 解除のログが登録した草原を指すよう、登録に使ったパスを持つ。
        Container::String m_RegisteredFieldPath;
    };
} // namespace NorvesLib::Core::Component
