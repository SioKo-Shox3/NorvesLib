#include "GameModes/AssetPreview/AssetPreviewTextureBoard.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Rendering/CanvasView.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "Core/Public/Rendering/SceneProxy.h"
#include "Core/Public/UI/UiTypes.h"

#include <algorithm>
#include <cstdint>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    namespace Rendering = NorvesLib::Core::Rendering;

    bool AssetPreviewTextureBoard::Create(Core::GameMode::GameModeContext& ctx)
    {
        m_bAvailable = static_cast<bool>(ctx.EngineRef.GetRenderWorld().GetRenderingCoordinator().GetCanvasView());
        return m_bAvailable;
    }

    void AssetPreviewTextureBoard::Show(Rendering::TextureHandle texture, AssetViewerChannel channel)
    {
        if (!IsAvailable() || !texture.IsValid())
        {
            Hide();
            return;
        }
        m_Texture = texture;
        m_Channel = channel;
        m_bVisible = true;
    }

    void AssetPreviewTextureBoard::Hide()
    {
        m_bVisible = false;
        m_Texture = Rendering::TextureHandle::Invalid();
    }

    void AssetPreviewTextureBoard::Destroy()
    {
        Hide();
        m_bAvailable = false;
    }

    void AssetPreviewTextureBoard::Submit(Rendering::RenderingCoordinator& coordinator) const
    {
        if (!IsVisible() || !m_Texture.IsValid())
        {
            return;
        }
        const auto canvas = coordinator.GetCanvasView();
        if (!canvas)
        {
            return;
        }

        constexpr float kMarginPx = 16.0f;
        constexpr float kMaxSizePx = 256.0f;
        constexpr float kMinSizePx = 16.0f;
        const float width = static_cast<float>(canvas->GetWidth());
        const float height = static_cast<float>(canvas->GetHeight());
        const float size = std::min(kMaxSizePx, std::min(width, height) - 2.0f * kMarginPx);
        if (size < kMinSizePx)
        {
            return;
        }

        constexpr uint64_t kAssetPreviewBoardId = 0x4150000000000001ull;
        Rendering::BoardProxy proxy;
        proxy.ObjectId = kAssetPreviewBoardId;
        proxy.ComponentId = kAssetPreviewBoardId;
        proxy.Space = Rendering::BoardSpace::ScreenSpace;
        proxy.LayerMask = Rendering::RenderLayer::UI;
        proxy.RenderSubtype = Rendering::BoardRenderSubtype::Standard;
        proxy.ShaderKind = Rendering::BoardShaderKind::Standard;
        proxy.Texture = m_Texture;
        const auto params = MakeAssetViewerChannelParams(m_Channel);
        proxy.Tint = params.Tint;
        proxy.ShaderParams = params.ChannelRow;
        // 元の色では透明度を保ち、単一チャンネルの濃淡は背景と混ぜずに表示する。
        proxy.BlendModeProp = m_Channel == AssetViewerChannel::Color
                                  ? Rendering::BlendMode::Translucent
                                  : Rendering::BlendMode::Opaque;
        proxy.Pivot = {0.0f, 0.0f};
        proxy.SizePx = {size, size};
        // Canvas の原点は左下。右端と下端から同じ余白を取る。
        proxy.WorldTransform.SetTranslationRow({width - size - kMarginPx, kMarginPx, 0.0f});
        proxy.PreviousWorldTransform = proxy.WorldTransform;
        // BoardComponent の既定と同じ向きで画像全体を使う。
        proxy.UVRect = {0.0f, 0.0f, 1.0f, 1.0f};
        proxy.LayerPriority = Core::UI::GetUiLayerPriority(Core::UI::UiLayer::Fade) + 1u;
        proxy.OrderInLayer = UINT32_MAX;
        proxy.SortKey = Rendering::BoardProxy::ComputeSortKey(proxy.LayerPriority, proxy.OrderInLayer);
        proxy.bVisible = true;

        // エンジンがこのフレームに集めた板を残し、プレビューを 1 枚だけ加える。
        auto proxies = canvas->GetTransientBoardProxies();
        proxies.push_back(proxy);
        canvas->SetTransientBoardProxies(proxies);
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
