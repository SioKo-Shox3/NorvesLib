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

        // 地図の端では矢印が小窓の端に寄る。回転しても四隅が外に出ないよう、外接円が収まる位置まで内側へ寄せる。
        bool ClampPlayerArrowCenter(const Ui::UiRect& rect, bool bCircle, float sizePx, float& x, float& y)
        {
            const float radius = sizePx * std::sqrt(2.0f) * 0.5f;
            if (!bCircle)
            {
                if (rect.Width < 2.0f * radius || rect.Height < 2.0f * radius) return false;
                x = std::clamp(x, rect.X + radius, rect.Right() - radius);
                y = std::clamp(y, rect.Y + radius, rect.Bottom() - radius);
                return true;
            }

            const float maxDistance = (std::min)(rect.Width, rect.Height) * 0.5f - radius;
            if (maxDistance <= 0.0f) return false;

            const float centerX = rect.X + rect.Width * 0.5f;
            const float centerY = rect.Y + rect.Height * 0.5f;
            const float dx = x - centerX;
            const float dy = y - centerY;
            const float distance = std::hypot(dx, dy);
            if (distance > maxDistance)
            {
                const float scale = maxDistance / distance;
                x = centerX + dx * scale;
                y = centerY + dy * scale;
            }
            return true;
        }
    }

    float MiniMapWidget::GetVisibleAlpha(const Ui::UiHudChannels& channels, const MiniMapSettings& settings)
    {
        // 未登録のチャンネルには GetAlpha が HUD 全体の不透明度を返すので、先に登録を確かめる。
        if (channels.FindPolicy(settings.Channel) == nullptr) return 0.0f;
        return channels.GetAlpha(settings.Channel);
    }

    bool MiniMapWidget::Draw(const Ui::UiWidgetContext& widgets, const Ui::UiHudChannels& channels,
                             const MapProjection& projection, const MapBoardTexture& texture, const MapPlayerPose* player,
                             const MiniMapSettings& settings)
    {
        const float alpha = GetVisibleAlpha(channels, settings);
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
            float x = static_cast<float>(rect.X + (uv.U - left) / (2.0 * hu) * rect.Width);
            float y = static_cast<float>(rect.Y + (uv.V - top) / (2.0 * hv) * rect.Height);
            const MapWindow window{0.5, 0.5, 1.0, 0.0, 0.0, rect.Width, rect.Height};
            const float angle = WorldYawToScreenRadians(projection, window, player->WorldX, player->WorldZ,
                                                        player->YawDegrees);
            auto color = GetMapMarkerColor(MapMarkerCategory::Player);
            color.w *= alpha;
            Ui::UiQuad arrow;
            const float sizePx = widgets.Scale.DpToPx(settings.PlayerIconSizeDp);
            if (ClampPlayerArrowCenter(rect, settings.bCircle, sizePx, x, y) &&
                MakePlayerArrowQuad(widgets.Atlas, x, y, sizePx, angle, color, arrow))
            {
                // 板の左上を整数に丸めると外接円がはみ出すことがあるので、補正後の中心をそのまま使う。
                arrow.RectPx.X = x - sizePx * 0.5f;
                arrow.RectPx.Y = y - sizePx * 0.5f;
                drawList.AddQuad(arrow);
            }
        }
        drawList.SetLayer(previousLayer);
        return drawn;
    }
}
