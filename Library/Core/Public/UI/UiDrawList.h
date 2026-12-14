// UI の四角形を Canvas の一時の板へ変える描画の列。
#pragma once

#include "UI/UiTypes.h"
#include "Container/VariableArray.h"
#include "Rendering/SceneProxy.h"

namespace NorvesLib::Core::UI
{
    inline constexpr uint64_t kUiUntrackedTextureClearSerial = UINT64_MAX;

    struct UiQuad
    {
        /// 画面の左上を原点とし、Y が下に増える矩形。呼び出し側で整数 px に丸める。
        UiRect RectPx;
        /// 無効なハンドルもそのまま渡す。Canvas は 1×1 の白テクスチャで描く。
        Rendering::TextureHandle Texture = Rendering::TextureHandle::Invalid();
        /// テクスチャの左上を基準とする (u, v, 幅, 高さ)。板に渡すときに V の向きを反転する。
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
        /// テクスチャを登録した時の資源の消去番号。既定値では照合しない。
        uint64_t TextureClearSerial = kUiUntrackedTextureClearSerial;
    };

    /// GameThread 専用。毎フレーム Reset してから板を積み、AppendTo で一時の板の列へ足す。
    /// 矩形とクリップを UI の左上原点で受け取り、Canvas の左下原点の板へ変換する。
    /// Canvas は各層で面、絵、文字の順に描き、同じ種別では追加順を保つ。テクスチャ、合成、
    /// パイプライン、サンプラー、シェーダーの種類が一致する板が続くとバッチにまとめられる。
    /// 無回転の板はクリップに合わせて矩形と UV を詰め、交差しない板は出さない。
    /// 円弧と円マスクは元の板の中で残る範囲を LocalUVRect で渡し、元の円の中心と半径を保つ。
    /// 回転した板はクリップにかかわらず元の形で出す。
    class UiDrawList
    {
    public:
        /// Canvas 座標への変換に使う画面の高さ（px）。Reset 後も保持し、0 以下の間は板を出さない。
        void SetViewportHeight(float height);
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
        /// 登録後に資源が消去された板を除いて追加する。
        void AppendTo(Container::VariableArray<Rendering::BoardProxy>& outProxies, uint64_t currentTextureClearSerial) const;
        size_t GetCount() const;

    private:
        float m_ViewportHeight = 0.0f;
        UiLayer m_Layer = UiLayer::Hud;
        Container::VariableArray<UiRect> m_ClipStack;
        Container::VariableArray<float> m_GroupAlphaStack;
        Container::VariableArray<Rendering::BoardProxy> m_Proxies;
        Container::VariableArray<uint64_t> m_TextureClearSerials;
    };
} // namespace NorvesLib::Core::UI
