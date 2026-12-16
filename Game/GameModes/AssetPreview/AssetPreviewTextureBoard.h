#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/Rendering/RenderTypes.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"

namespace NorvesLib::Core::Component
{
    class BoardComponent;
} // namespace NorvesLib::Core::Component

namespace Game::GameModes
{
    /// 材質から借りたテクスチャを画面上に表示する。
    /// 板はシーンの Scope が追跡する Entity に属する。Leave の先頭で Destroy を呼び、退場後は板に触れないこと。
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
        bool IsAvailable() const { return m_pBoard != nullptr; }

    private:
        NorvesLib::Core::Component::BoardComponent* m_pBoard = nullptr;
    };
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
