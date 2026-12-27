// UI の四角形にクリップとグループの透明度を適用し、Canvas の一時の板を組み立てる。
#include "UI/UiDrawList.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include <algorithm>

namespace NorvesLib::Core::UI
{
    namespace
    {
        /// 上位 16 ビットの「UI」は UI の一時の板の印。粒子の印である最上位ビットは 0。
        constexpr uint64_t kUiBoardIdPrefix = 0x5549000000000000ull;
    }

    void UiDrawList::SetViewportHeight(float height)
    {
        m_ViewportHeight = height;
    }

    void UiDrawList::Reset()
    {
        if (!m_ClipStack.empty() || !m_GroupAlphaStack.empty())
        {
            LOG_WARNING("UI のクリップまたはグループの alpha が積まれたままフレームを終えました");
        }
        m_ClipStack.clear();
        m_GroupAlphaStack.clear();
        m_Proxies.clear();
        m_TextureClearSerials.clear();
        m_Layer = UiLayer::Hud;
    }

    void UiDrawList::SetLayer(UiLayer layer)
    {
        m_Layer = layer;
    }

    UiLayer UiDrawList::GetLayer() const
    {
        return m_Layer;
    }

    void UiDrawList::PushClipRect(const UiRect& rectPx)
    {
        m_ClipStack.push_back(HasClipRect() ? UiRect::Intersect(m_ClipStack.back(), rectPx) : rectPx);
    }

    void UiDrawList::PopClipRect()
    {
        if (HasClipRect())
        {
            m_ClipStack.pop_back();
        }
    }

    bool UiDrawList::HasClipRect() const
    {
        return !m_ClipStack.empty();
    }

    UiRect UiDrawList::GetClipRect() const
    {
        return HasClipRect() ? m_ClipStack.back() : UiRect{};
    }

    void UiDrawList::PushGroupAlpha(float alpha)
    {
        m_GroupAlphaStack.push_back(GetGroupAlpha() * std::clamp(alpha, 0.0f, 1.0f));
    }

    void UiDrawList::PopGroupAlpha()
    {
        if (!m_GroupAlphaStack.empty())
        {
            m_GroupAlphaStack.pop_back();
        }
    }

    float UiDrawList::GetGroupAlpha() const
    {
        return m_GroupAlphaStack.empty() ? 1.0f : m_GroupAlphaStack.back();
    }

    bool UiDrawList::AddQuad(const UiQuad& quad)
    {
        const float alpha = quad.ColorLinear.w * GetGroupAlpha();
        if (m_ViewportHeight <= 0.0f || quad.RectPx.IsEmpty() || alpha <= 0.0f)
        {
            return false;
        }

        UiRect rect = quad.RectPx;
        Math::Vector4 uv = quad.UVRect;
        Math::Vector4 localUV(0.0f, 0.0f, 1.0f, 1.0f);
        const bool rotated = quad.RotationRadians != 0.0f;
        if (!rotated && HasClipRect())
        {
            const UiRect clip = GetClipRect();
            const UiRect visible = UiRect::Intersect(rect, clip);
            if (visible.IsEmpty())
            {
                return false;
            }
            localUV = {(visible.X - rect.X) / rect.Width, (rect.Bottom() - visible.Bottom()) / rect.Height,
                       visible.Width / rect.Width, visible.Height / rect.Height};
            uv.x += uv.z * localUV.x;
            uv.y += uv.w * ((visible.Y - rect.Y) / rect.Height);
            uv.z *= localUV.z;
            uv.w *= localUV.w;
            rect = visible;
        }

        Rendering::BoardProxy& proxy = m_Proxies.emplace_back();
        m_TextureClearSerials.push_back(quad.TextureClearSerial);
        const uint32_t sequence = static_cast<uint32_t>(m_Proxies.size());
        proxy.ObjectId = kUiBoardIdPrefix | sequence;
        proxy.ComponentId = proxy.ObjectId;
        proxy.LayerPriority = GetUiLayerPriority(m_Layer);
        proxy.OrderInLayer = MakeUiOrderInLayer(quad.Category, sequence);
        proxy.SortKey = Rendering::BoardProxy::ComputeSortKey(proxy.LayerPriority, proxy.OrderInLayer);
        proxy.Texture = quad.Texture;
        proxy.UVRect = {uv.x, uv.y + uv.w, uv.z, -uv.w};
        proxy.LocalUVRect = localUV;
        proxy.Sampler = quad.Sampler;
        proxy.ShaderKind = quad.ShaderKind;
        proxy.ShaderParams = quad.ShaderParams;
        proxy.BlendModeProp = quad.Blend;
        proxy.LayerMask = Rendering::RenderLayer::UI;
        proxy.Space = Rendering::BoardSpace::ScreenSpace;
        proxy.bVisible = true;
        proxy.Tint = {quad.ColorLinear.x, quad.ColorLinear.y, quad.ColorLinear.z, alpha};
        proxy.SizePx = {rect.Width, rect.Height};

        if (rotated)
        {
            const auto& p = quad.RotationPivot;
            proxy.Pivot = {p.x, 1.0f - p.y};
            // Canvas が X 軸に使う第 0 行は (cosθ, -sinθ) なので、正の UI 角で右向きの軸が上を向くようにする。
            proxy.WorldTransform = Math::MatrixUtils::CreateRotationZ(-quad.RotationRadians);
            proxy.WorldTransform.SetTranslationRow({rect.X + rect.Width * p.x,
                                                   m_ViewportHeight - (rect.Y + rect.Height * p.y), 0.0f});
        }
        else
        {
            proxy.Pivot = {0.0f, 0.0f};
            proxy.WorldTransform.SetTranslationRow({rect.X, m_ViewportHeight - rect.Bottom(), 0.0f});
        }
        proxy.PreviousWorldTransform = proxy.WorldTransform;
        return true;
    }

    const Container::VariableArray<Rendering::BoardProxy>& UiDrawList::GetProxies() const
    {
        return m_Proxies;
    }

    void UiDrawList::AppendTo(Container::VariableArray<Rendering::BoardProxy>& outProxies) const
    {
        outProxies.insert(outProxies.end(), m_Proxies.begin(), m_Proxies.end());
    }

    void UiDrawList::AppendTo(Container::VariableArray<Rendering::BoardProxy>& outProxies, uint64_t currentTextureClearSerial) const
    {
        outProxies.reserve(outProxies.size() + m_Proxies.size());
        for (size_t i = 0; i < m_Proxies.size(); ++i)
        {
            const uint64_t serial = m_TextureClearSerials[i];
            if (serial == kUiUntrackedTextureClearSerial || serial == currentTextureClearSerial)
            {
                outProxies.push_back(m_Proxies[i]);
            }
        }
    }

    size_t UiDrawList::GetCount() const
    {
        return m_Proxies.size();
    }
} // namespace NorvesLib::Core::UI
