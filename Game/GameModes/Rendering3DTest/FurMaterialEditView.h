#pragma once

#if defined(NORVES_ENABLE_IMGUI)

// シーン内のスキンにファー材質を一時的に割り当て、元の JSON に調整値を保存する。
#include "Core/Public/Container/Map.h"
#include "Core/Public/GameMode/ISubRoutine.h"
#include "Core/Public/Rendering/FurMaterialAsset.h"
#include "ImGuiModule/IImGuiView.h"

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
}

namespace Game::GameModes
{
    struct Rendering3DTestData;

    class FurMaterialEditView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        FurMaterialEditView(NorvesLib::Core::GameMode::GameModeContext& ctx, Rendering3DTestData& data)
            : m_World(ctx.WorldRef), m_Resources(ctx.RenderResourcesRef), m_Data(data)
        {
        }

        void OnImGui() override;
        void RestoreAndReset();

        const char* GetViewName() const override
        {
            return "FurMaterialEdit";
        }

    private:
        using Skin = NorvesLib::Core::Component::SkinnedMeshComponent;
        using Material = NorvesLib::Core::Rendering::MaterialHandle;
        using Asset = NorvesLib::Core::Rendering::FurMaterialAsset;

        struct SlotEdit
        {
            Material Original;
            Material Assigned;
        };

        struct CoatWetness
        {
            uint64_t OwnerId;
            uint64_t SkinId;
            float Wetness;
            float SkinWetness;
            bool bFrozen;
        };

        void DrawLoad();
        void DrawSkin(Material material);
        void DrawSlot(Skin& skin, Material material);
        void DrawValues(Asset& asset);
        void DrawSave(Asset& asset);

        NorvesLib::Core::World& m_World;
        NorvesLib::Core::Rendering::RenderResources& m_Resources;
        Rendering3DTestData& m_Data;

        char m_Path[1024] = "Assets/Materials/Fur/phantom.furmat.json";
        NorvesLib::Core::Container::Map<NorvesLib::Core::Container::AnsiString, Asset> m_Assets;
        Asset* m_Selected = nullptr;
        const char* m_LoadError = nullptr;
        const char* m_EditError = nullptr;
        NorvesLib::Core::Container::AnsiString m_SaveResult;
        uint64_t m_FirstRevision = 0;
        bool m_bRevisionPending = false;

        // スキンの選択と復元には、並び順が変わっても同じ相手を指すコンポーネント ID を使う。
        uint64_t m_SkinId = 0;
        uint32_t m_Slot = 0;
        const char* m_SlotError = nullptr;
        using SlotEdits = NorvesLib::Core::Container::Map<uint32_t, SlotEdit>;
        NorvesLib::Core::Container::Map<uint64_t, SlotEdits> m_Slots;
        NorvesLib::Core::Container::Map<uint64_t, float> m_OriginalWetness;
        // 毛の部品ごとに、最初の操作の直前に部品とスキンが持っていた値を控える。
        NorvesLib::Core::Container::Map<uint64_t, CoatWetness> m_OriginalCoatWetness;
    };

    class FurMaterialEditSubRoutine final : public NorvesLib::Core::GameMode::ISubRoutine
    {
    public:
        FurMaterialEditSubRoutine(NorvesLib::Core::GameMode::GameModeContext& ctx, Rendering3DTestData& data)
            : m_View(ctx, data)
        {
        }

        void Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx) override;

        const char* DebugName() const override
        {
            return "FurMaterialEditSubRoutine";
        }

    private:
        FurMaterialEditView m_View;
    };
}

#endif
