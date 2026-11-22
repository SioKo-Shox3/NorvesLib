// UI の四角形を Canvas の一時の板へ変える描画の列。
#pragma once

#include "UI/UiTypes.h"
#include "Container/VariableArray.h"
#include "Rendering/SceneProxy.h"

namespace NorvesLib::Core::UI
{
    struct UiQuad
    {
        /// 画面の左上を原点とする矩形。呼び出し側で整数 px に丸める。
        UiRect RectPx;
        /// 無効なハンドルもそのまま渡す。Canvas は 1×1 の白テクスチャで描く。
        Rendering::TextureHandle Texture = Rendering::TextureHandle::Invalid();
        /// テクスチャ上の (u, v, 幅, 高さ)。
        Math::Vector4 UVRect{0.0f, 0.0f, 1.0f, 1.0f};
        /// 線形色。alpha にだけグループの累積 alpha を掛ける。
        Math::Vector4 ColorLinear{1.0f, 1.0f, 1.0f, 1.0f};
        UiDrawCategory Category = UiDrawCategory::Surface;
        Rendering::BoardSampler Sampler = Rendering::BoardSampler::LinearClamp;
        Rendering::BoardShaderKind ShaderKind = Rendering::BoardShaderKind::Standard;
        Math::Vector4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};
        Rendering::BlendMode Blend = Rendering::BlendMode::Translucent;
        /// 正の角度は画面で反時計回り。右向きの軸が画面の上へ回る。
        float RotationRadians = 0.0f;
        /// 板の中の回転中心。左上が (0, 0)、右下が (1, 1)。
        Math::Vector2 RotationPivot{0.5f, 0.5f};
    };

    /// GameThread 専用。毎フレーム Reset してから板を積み、AppendTo で一時の板の列へ足す。
    /// Canvas は各層で面、絵、文字の順に描き、同じ種別では追加順を保つ。テクスチャ、合成、
    /// パイプライン、サンプラー、シェーダーの種類が一致する板が続くとバッチにまとめられる。
    /// クリップの交わりで無回転の標準の板は矩形と UV を詰める。他のシェーダーでは完全に
    /// 外れた板だけを捨て、回転した板はクリップにかかわらず元の形で出す。
    class UiDrawList
    {
    public:
        void Reset();
        void SetLayer(UiLayer layer);
        UiLayer GetLayer() const;

        void PushClipRect(const UiRect& rectPx);
        void PopClipRect();
        bool HasClipRect() const;
        /// クリップがなければ空の矩形を返す。有無は HasClipRect で判定する。
        UiRect GetClipRect() const;

        void PushGroupAlpha(float alpha);
        void PopGroupAlpha();
        float GetGroupAlpha() const;

        bool AddQuad(const UiQuad& quad);
        const Container::VariableArray<Rendering::BoardProxy>& GetProxies() const;
        void AppendTo(Container::VariableArray<Rendering::BoardProxy>& outProxies) const;
        size_t GetCount() const;

    private:
        UiLayer m_Layer = UiLayer::Hud;
        Container::VariableArray<UiRect> m_ClipStack;
        Container::VariableArray<float> m_GroupAlphaStack;
        Container::VariableArray<Rendering::BoardProxy> m_Proxies;
    };
} // namespace NorvesLib::Core::UI
