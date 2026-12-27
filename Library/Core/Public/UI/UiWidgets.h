// UI の部品(Panel・NineSlice・Label・Image・Gauge)。
#pragma once

#include "Rendering/RenderTypes.h"
#include "Text/TextLayout.h"
#include "UI/UiTypes.h"

namespace NorvesLib::Core::UI
{
    class UiDrawList;
    class UiScaleModel;
    class UiAtlas;
    class UiTextStyles;

    /// 文中の {icon:Action} の中身。GameThread 専用。
    struct UiInlineIcon
    {
        Rendering::TextureHandle Texture; ///< 無効なら FallbackText を文字として組む。
        Math::Vector4 UVRect{0.0f, 0.0f, 0.0f, 0.0f};
        Container::AnsiString FallbackText; ///< 画像がないときに代わりに組む UTF-8 の文字列。
    };

    /// GameThread でラベル内のアイコンを解決する。
    class IUiInlineIconSource
    {
    public:
        virtual ~IUiInlineIconSource() = default;
        /// action は {icon:...} の中身。false なら記法を残し、幅だけ確保して何も描かない。
        /// 現在の入力文脈で action 全体を操作名として解決し、ドット（.）で文脈を分けない。
        virtual bool ResolveInlineIcon(Container::AnsiStringView action, UiInlineIcon& out) const = 0;
        /// 解決の結果が変わり得るたびに増える。
        virtual uint64_t GetInlineIconGeneration() const = 0;
    };

    /// 部品は GameThread 専用。呼ぶ前に DrawList.SetLayer で描画先の層を選ぶ。
    /// 矩形には UiScaleModel::ResolveAnchor などで四辺を整数 px に丸めたものを渡す。
    /// 同じ層の中では面、絵、文字の順に描画する。
    struct UiWidgetContext
    {
        UiDrawList& DrawList;
        const UiScaleModel& Scale;
        const UiAtlas& Atlas;
        UiTextStyles* TextStyles = nullptr; ///< 省略すると文字を描かない。
        const IUiInlineIconSource* InlineIcons = nullptr;
    };

    void DrawPanel(const UiWidgetContext& ctx, const UiRect& rectPx, const Math::Vector4& colorLinear,
                   UiDrawCategory category = UiDrawCategory::Surface);
    /// 領域が見つかれば true。四隅の寸法を保ち、入りきらない枠は比率を保って縮める。
    bool DrawNineSlice(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region,
                       const Math::Vector4& colorLinear, UiDrawCategory category = UiDrawCategory::Surface);
    /// 領域の余白を除いた矩形を返す。未登録の領域は余白を 0 とする。
    UiRect GetNineSliceContentRect(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region);

    /// 領域が見つかれば true。
    bool DrawImage(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region,
                   const Math::Vector4& colorLinear);
    void DrawImage(const UiWidgetContext& ctx, const UiRect& rectPx, Rendering::TextureHandle texture,
                   const Math::Vector4& uvRect, const Math::Vector4& colorLinear,
                   Rendering::BoardSampler sampler = Rendering::BoardSampler::LinearClamp);

    struct UiLabelParams
    {
        Container::AnsiStringView Style = "body";
        Math::Vector4 ColorLinear{1.0f, 1.0f, 1.0f, 1.0f};
        TextAlign Align = TextAlign::Left;
        float VerticalAlign = 0.0f; ///< 0 は上、0.5 は中央、1 は下。
        bool bWrap = true; ///< 箱の幅で折り返す。
        uint32_t MaxLines = 0; ///< 0 は無制限。
        bool bEllipsis = true;
        float LineSpacing = 1.0f;
    };

    /// 描いた字形とアイコンの外接矩形を px で返す。何も描けなければ空の矩形を返す。
    UiRect DrawLabel(const UiWidgetContext& ctx, const UiRect& boxPx, Container::AnsiStringView utf8,
                     const UiLabelParams& params);

    enum class UiGaugeFillDirection : uint8_t { LeftToRight, RightToLeft, BottomToTop, TopToBottom };

    struct UiGaugeBarParams
    {
        Math::Vector4 TrackColorLinear{0.0f, 0.0f, 0.0f, 0.5f};
        Math::Vector4 FillColorLinear{1.0f, 1.0f, 1.0f, 1.0f};
        UiGaugeFillDirection Direction = UiGaugeFillDirection::LeftToRight;
        Container::AnsiStringView TrackRegion; ///< 下地の 9 スライス領域。空なら白の面に着色する。
    };

    void DrawGaugeBar(const UiWidgetContext& ctx, const UiRect& rectPx, float fill01, const UiGaugeBarParams& params);

    struct UiGaugeArcParams
    {
        Math::Vector4 TrackColorLinear{0.0f, 0.0f, 0.0f, 0.5f}; ///< alpha が 0 なら下地を省く。
        Math::Vector4 FillColorLinear{1.0f, 1.0f, 1.0f, 1.0f};
        float StartTurns = 0.0f; ///< 真上を 0、右を 0.25 とする回転数。
        float InnerRadiusRatio = 0.7f; ///< 0 で扇形になる。
        bool bClockwise = true;
    };

    /// シェーダーが板に内接する形を描くため、正方形以外の矩形も指定できる。
    void DrawGaugeArc(const UiWidgetContext& ctx, const UiRect& rectPx, float fill01, const UiGaugeArcParams& params);
} // namespace NorvesLib::Core::UI
