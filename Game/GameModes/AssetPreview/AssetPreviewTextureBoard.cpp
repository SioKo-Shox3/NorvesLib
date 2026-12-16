#include "GameModes/AssetPreview/AssetPreviewTextureBoard.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Component/BoardComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/CanvasView.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    namespace Rendering = NorvesLib::Core::Rendering;

    bool AssetPreviewTextureBoard::Create(Core::GameMode::GameModeContext& ctx)
    {
        const auto canvas = ctx.EngineRef.GetRenderWorld().GetRenderingCoordinator().GetCanvasView();
        if (!canvas)
        {
            return false;
        }
        if (IsAvailable())
        {
            return true;
        }

        auto* entity = ctx.WorldRef.SpawnObject<Core::Entity>();
        if (!entity)
        {
            return false;
        }
        ctx.ScopeRef.TrackObject(entity);

        // 作成時の画面右下に置く。余白が取れないときは左端または上端に寄せる。
        constexpr float kSizePx = 256.0f;
        constexpr float kMarginPx = 16.0f;
        const float x = static_cast<float>(canvas->GetWidth()) - kSizePx - kMarginPx;
        const float y = static_cast<float>(canvas->GetHeight()) - kSizePx - kMarginPx;
        entity->SetPosition(x > 0.0f ? x : 0.0f, y > 0.0f ? y : 0.0f, 0.0f);

        m_pBoard = ctx.WorldRef.CreateComponent<Core::Component::BoardComponent>(entity);
        if (!m_pBoard)
        {
            return false;
        }

        m_pBoard->SetVisible(false);
        m_pBoard->SetBoardSpace(Rendering::BoardSpace::ScreenSpace);
        m_pBoard->SetRenderLayer(Rendering::RenderLayer::UI);
        m_pBoard->SetSizePx(Math::Vector2(kSizePx, kSizePx));
        m_pBoard->SetPivot(Math::Vector2(0.0f, 0.0f));
        m_pBoard->SetShaderKind(Rendering::BoardShaderKind::Standard);
        return true;
    }

    void AssetPreviewTextureBoard::Show(Rendering::TextureHandle texture, AssetViewerChannel channel)
    {
        if (!texture.IsValid())
        {
            Hide();
            return;
        }
        if (!m_pBoard)
        {
            return;
        }

        const auto params = MakeAssetViewerChannelParams(channel);
        m_pBoard->SetTextureHandle(texture);
        m_pBoard->SetTint(params.Tint);
        m_pBoard->SetShaderParams(params.ChannelRow);
        // 元の色では透明度を保ち、単一チャンネルの濃淡は背景と混ぜずに表示する。
        m_pBoard->SetBlendMode(channel == AssetViewerChannel::Color
                                   ? Rendering::BlendMode::Translucent
                                   : Rendering::BlendMode::Opaque);
        m_pBoard->SetVisible(true);
    }

    void AssetPreviewTextureBoard::Hide()
    {
        if (m_pBoard)
        {
            m_pBoard->SetVisible(false);
            m_pBoard->SetTextureHandle(Rendering::TextureHandle::Invalid());
        }
    }

    void AssetPreviewTextureBoard::Destroy()
    {
        Hide();
        m_pBoard = nullptr;
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
