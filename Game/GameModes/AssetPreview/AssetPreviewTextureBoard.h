#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/Rendering/RenderTypes.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"

namespace NorvesLib::Core::Rendering
{
    class RenderingCoordinator;
} // namespace NorvesLib::Core::Rendering

namespace Game::GameModes
{
    /// 表示中は描画の直前に、材質から借りたテクスチャを画面右下の板に貼る。
    class AssetPreviewTextureBoard
    {
    public:
        AssetPreviewTextureBoard() = default;
        AssetPreviewTextureBoard(const AssetPreviewTextureBoard&) = delete;
        AssetPreviewTextureBoard& operator=(const AssetPreviewTextureBoard&) = delete;

        bool Create(NorvesLib::Core::GameMode::GameModeContext& ctx);
        void Show(NorvesLib::Core::Rendering::TextureHandle texture, AssetViewerChannel channel);
        void Hide();
        void Destroy();
        bool IsAvailable() const { return m_bAvailable; }
        bool IsVisible() const { return m_bVisible; }
        void Submit(NorvesLib::Core::Rendering::RenderingCoordinator& coordinator) const;

    private:
        bool m_bAvailable = false;
        bool m_bVisible = false;
        NorvesLib::Core::Rendering::TextureHandle m_Texture = NorvesLib::Core::Rendering::TextureHandle::Invalid();
        AssetViewerChannel m_Channel = AssetViewerChannel::Color;
    };
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
