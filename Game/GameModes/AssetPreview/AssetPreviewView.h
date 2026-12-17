#if defined(NORVES_ENABLE_IMGUI)

#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/Rendering/RenderTypes.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"
#include "ImGuiModule/IImGuiView.h"

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Debug
{
    class TuningRegistry;
}

namespace Game::GameModes
{
    struct AssetPreviewData;
    class AssetPreviewLoadProfileTap;
    class AssetPreviewTextureBoard;

    /// 配置した資産の情報を表示し、回転やアニメーションを操作する。
    class AssetPreviewView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        AssetPreviewView() = default;
        ~AssetPreviewView() override;
        AssetPreviewView(const AssetPreviewView&) = delete;
        AssetPreviewView& operator=(const AssetPreviewView&) = delete;

        /// Attach 後は、借りた板や資産を破棄する前に、モードの Leave の先頭で Detach を呼ぶこと。
        void Attach(NorvesLib::Core::GameMode::GameModeContext& ctx, AssetPreviewData& data,
                    AssetPreviewTextureBoard* pBoard, const AssetPreviewLoadProfileTap* pLoadProfile);
        void Detach();
        /// 板を描画に渡す前に、そのフレームの差し替えを反映する。
        void RefreshAfterSwap();
        void OnImGui() override;
        const char* GetViewName() const override { return "AssetPreview"; }

    private:
        struct Violation
        {
            size_t AssetIndex;
            AssetViewerLimitViolation Detail;
        };

        void SelectAsset(size_t index);
        void RebuildSummaries();
        void DrawPlacedAssets();
        void DrawTextureControls(const AssetViewerAssetSummary& summary);
        void DrawViolations() const;
        void DrawMissingItems() const;

        NorvesLib::Core::World* m_pWorld = nullptr;
        NorvesLib::Core::Rendering::RenderWorld* m_pRenderWorld = nullptr;
        NorvesLib::Core::Rendering::RenderResources* m_pRenderResources = nullptr;
        const NorvesLib::Debug::TuningRegistry* m_pRegistry = nullptr;
        AssetPreviewData* m_pData = nullptr;
        AssetPreviewTextureBoard* m_pBoard = nullptr;
        const AssetPreviewLoadProfileTap* m_pLoadProfile = nullptr;

        NorvesLib::Core::Rendering::DebugViewMode m_EntryMode = NorvesLib::Core::Rendering::DebugViewMode::Normal;
        bool m_bChangedMode = false;
        uint64_t m_SwapCount = 0;
        size_t m_AssetIndex = 0;
        size_t m_TextureIndex = 0;
        AssetViewerChannel m_Channel = AssetViewerChannel::Color;
        bool m_bClipFailed = false;

        NorvesLib::Core::Container::VariableArray<AssetViewerAssetSummary> m_Summaries;
        NorvesLib::Core::Container::VariableArray<Violation> m_Violations;
        AssetViewerTotals m_Totals;
    };
} // 名前空間 Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI
