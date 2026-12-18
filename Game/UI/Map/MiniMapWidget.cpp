// 地図からプレイヤーの周囲を切り出し、向きを示す矢印とともに HUD に描く。
#include "UI/Map/MiniMapWidget.h"

#include "UI/Map/MapFogBoards.h"
#include "UI/Map/MapMarkerBoards.h"
#include "UI/Map/MapWorldSources.h"
#include "UI/UiHudChannel.h"
#include "UI/UiScaleModel.h"
#include "UI/UiWidgets.h"
#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        namespace Rendering = NorvesLib::Core::Rendering;
        namespace Ui = NorvesLib::Core::UI;

        Ui::UiRect ResolveMiniMapRect(const Ui::UiScaleModel& scale, const Ui::UiHudChannels& channels,
                                      const MiniMapSettings& settings)
        {
            if (const auto* anchor = channels.FindAnchor(settings.Channel))
            {
                return scale.ResolveAnchor(*anchor);
            }

            const auto viewport = scale.GetViewportRect();
            const float margin = scale.DpToPx(settings.MarginDp);
            const float size = scale.DpToPx(settings.SizeDp);
            const float side = Ui::UiScaleModel::SnapPx(size);
            return {Ui::UiScaleModel::SnapPx(viewport.Right() - margin - size),
                    Ui::UiScaleModel::SnapPx(viewport.Y + margin), side, side};
        }

        double ClampCenter(double center, double halfExtent)
        {
            return halfExtent < 0.5 ? std::clamp(center, halfExtent, 1.0 - halfExtent) : 0.5;
        }
    }

    bool MiniMapWidget::Draw(const Ui::UiWidgetContext& widgets, const Ui::UiHudChannels& channels,
                             const MapProjection& projection, const MapBoardTexture& texture, const MapPlayerPose* player,
                             const MiniMapSettings& settings)
    {
        const float alpha = channels.GetAlpha(settings.Channel);
        if (alpha <= 0.0f || !projection.IsValid() || !texture.Texture.IsValid()) return false;

        const auto rect = ResolveMiniMapRect(widgets.Scale, channels, settings);
        if (rect.IsEmpty() || settings.MetersAcross <= 0.0 || !std::isfinite(settings.MetersAcross)) return false;

        const auto& transform = projection.GetTransform();
        const double halfMeters = settings.MetersAcross * 0.5;
        const double hu = halfMeters / (transform.ImageWidth * transform.PixelSizeMeters);
        const double hv = halfMeters / (transform.ImageHeight * transform.PixelSizeMeters);
        const auto uv = player ? projection.WorldToUV(player->WorldX, player->WorldZ) : Scene::MapUV{0.5, 0.5};
        const double left = ClampCenter(uv.U, hu) - hu;
        const double top = ClampCenter(uv.V, hv) - hv;

        Ui::UiQuad map;
        map.RectPx = rect;
        map.Texture = texture.Texture;
        map.TextureClearSerial = texture.TextureClearSerial;
        map.UVRect = {static_cast<float>(left), static_cast<float>(top),
                      static_cast<float>(2.0 * hu), static_cast<float>(2.0 * hv)};
        map.Category = Ui::UiDrawCategory::Image;
        map.Sampler = Rendering::BoardSampler::LinearMipClamp;
        map.ShaderKind = settings.bCircle ? Rendering::BoardShaderKind::CircleMask : Rendering::BoardShaderKind::Standard;
        map.Blend = Rendering::BlendMode::Translucent;
        map.ColorLinear = {1.0f, 1.0f, 1.0f, alpha};

        auto& drawList = widgets.DrawList;
        const auto previousLayer = drawList.GetLayer();
        drawList.SetLayer(Ui::UiLayer::Hud);
        const bool drawn = drawList.AddQuad(map);
        if (drawn && player)
        {
            // 地図の端では小窓の中心がずれるので、切り出した範囲を基準に矢印の位置を求める。
            const float x = static_cast<float>(rect.X + (uv.U - left) / (2.0 * hu) * rect.Width);
            const float y = static_cast<float>(rect.Y + (uv.V - top) / (2.0 * hv) * rect.Height);
            const MapWindow window{0.5, 0.5, 1.0, 0.0, 0.0, rect.Width, rect.Height};
            const float angle = WorldYawToScreenRadians(projection, window, player->WorldX, player->WorldZ,
                                                        player->YawDegrees);
            auto color = GetMapMarkerColor(MapMarkerCategory::Player);
            color.w *= alpha;
            Ui::UiQuad arrow;
            if (MakePlayerArrowQuad(widgets.Atlas, x, y, widgets.Scale.DpToPx(settings.PlayerIconSizeDp),
                                    angle, color, arrow))
            {
                drawList.AddQuad(arrow);
            }
        }
        drawList.SetLayer(previousLayer);
        return drawn;
    }
}
