// フォントのライセンス表記を読み込み、クレジット画面の窓に収まる部分を描く。
#include "CreditsScreen.h"
#include "MenuScreenLayout.h"
#include "Asset/AssetFileReader.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Text/StringTable.h"
#include "UI/UiDrawList.h"
#include "UI/UiTextStyles.h"
#include <algorithm>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        constexpr uint32_t kFirstSectionSlot = 0x100;
        constexpr size_t kMaxSections = kMenuBackSlot - kFirstSectionSlot;

        UiWidgetId SectionId(size_t index)
        {
            return MakeMenuId(EMenuScreen::Credits, kFirstSectionSlot + static_cast<uint32_t>(index));
        }

        // 折り返し後の行番号から、本文とフォーカスの印に共通の位置を求める。
        struct CreditRows
        {
            float RowPx;
            float SpacingPx;
            size_t FirstFileRow;
            size_t SecondFileRow;
            size_t TotalRows;

            float TopPx(size_t row) const
            {
                const int gaps = (row >= FirstFileRow) + (row >= SecondFileRow);
                return static_cast<float>(row) * RowPx + gaps * SpacingPx;
            }
        };

        UiWidgetId RegisterSections(const UiScreenTickContext& context, const MenuFrame& frame,
                                    const UiScrollListScope& scroll, const CreditRows& rows, bool& bNeedsInitialFocus)
        {
            // 最初の「下」で次の区切りの下端が窓を越えるよう、半分を超える行数にする。
            const size_t halfRows = static_cast<size_t>(frame.ViewPx.Height * 0.5f / rows.RowPx);
            const size_t minRows = 1 + (rows.TotalRows - 1) / kMaxSections;
            const size_t rowsPerSection = std::max(halfRows + 1, minRows);
            const size_t count = 1 + (rows.TotalRows - 1) / rowsPerSection;
            const UiWidgetId first = SectionId(0);
            const UiWidgetId last = SectionId(count - 1);
            const UiWidgetId focus = context.Interaction.GetFocus();
            if (context.bIsTop && focus != frame.BackId && (focus < first || focus > last))
            {
                // 倍率や窓の寸法が変わり、選んでいた区切りがなくなった。
                bNeedsInitialFocus = true;
            }
            const UiWidgetId ids[]{first, frame.BackId};
            SetMenuInitialFocus(context, ids, first, bNeedsInitialFocus);

            // 窓の外の区切りも方向移動の候補に残し、当たり判定だけを窓で切る。
            for (size_t i = 0; i < count; ++i)
            {
                const size_t start = i * rowsPerSection;
                const size_t end = std::min(start + rowsPerSection, rows.TotalRows);
                const float top = rows.TopPx(start);
                const auto box = scroll.ContentToScreen({0, top, frame.ViewPx.Width, rows.TopPx(end) - top});
                const auto state = context.Interaction.Register(UiFocusable{
                    .Id = SectionId(i),
                    .RectPx = box,
                    .NavUp = i == 0 ? kInvalidUiWidgetId : SectionId(i - 1),
                    .NavDown = i + 1 == count ? frame.BackId : SectionId(i + 1),
                });
                if (state.bFocused)
                {
                    const float width = UiScaleModel::SnapPx(context.Widgets.Scale.DpToPx(3.0f));
                    DrawPanel(context.Widgets, {box.X, box.Y, width, box.Height}, GetDefaultUiControlStyle().AccentColorLinear);
                }
            }
            return last;
        }
    } // namespace

    CreditsScreen::CreditsScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    CreditsScreen::EChoice CreditsScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void CreditsScreen::LoadLicense(const char* path, License& lines)
    {
        if (!lines.empty())
        {
            return;
        }
        const auto file = Asset::AssetFileReader().Read(Container::AnsiStringView(path));
        const auto* bytes = file.Blob.GetData();
        auto size = file.Blob.GetSize();
        if (size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        {
            bytes += 3;
            size -= 3;
        }
        if (!file.Succeeded() || size == 0)
        {
            NORVES_LOG_WARNING("CreditsScreen", "フォントのライセンス表記を %s から読み込めませんでした。", path);
            return;
        }

        // 改行だけを取り除き、空行と行頭・行末の空白を残す。
        Container::AnsiStringView text(reinterpret_cast<const char*>(bytes), size);
        for (;;)
        {
            const auto end = text.find('\n');
            auto line = text.substr(0, end);
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }
            lines.emplace_back().Text = Container::AnsiString(line);
            if (end == Container::AnsiStringView::npos)
            {
                break;
            }
            text.remove_prefix(end + 1);
        }
        m_LayoutWidthPx = 0.0f;
    }

    void CreditsScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
        m_Scroll = {};
        LoadLicense("Fonts/OFL-NotoSansJP.txt", m_Licenses[0]);
        LoadLicense("Fonts/OFL-Inter.txt", m_Licenses[1]);
    }

    UiWidgetId CreditsScreen::DrawCredits(const UiScreenTickContext& context, const MenuFrame& frame)
    {
        const auto& view = frame.ViewPx;
        // 印と本文の間に余白を残す。折り返しにも同じ幅を使う。
        const float textWidth = view.Width - frame.SpacingPx;
        const auto& widgets = context.Widgets;
        UiLabelParams label;
        const auto* metrics = widgets.TextStyles ? widgets.TextStyles->GetMetrics(label.Style) : nullptr;
        if (!metrics || metrics->GetLineAdvancePx() <= 0.0f || textWidth <= 0.0f || view.IsEmpty())
        {
            return kInvalidUiWidgetId;
        }

        // DrawLabel と同じく、フォントを作ったときの倍率に窓幅を換算して組版する。
        const float bakedScale = widgets.TextStyles->GetBakedUiScale(label.Style);
        const float ratio = bakedScale > 0.0f ? widgets.Scale.GetUiScale() / bakedScale : 1.0f;
        const float rowPx = metrics->GetLineAdvancePx() * ratio;
        TextLayoutSettings settings;
        settings.MaxWidthPx = textWidth / ratio;
        // タグのない文字の色も DrawLabel に合わせ、描くときに同じ組版結果を再利用する。
        settings.DefaultColor = {0.0f, 0.0f, 0.0f, -1.0f};
        const auto countRows = [&](Container::AnsiStringView text) -> size_t
        {
            if (text.empty())
            {
                return 1;
            }
            const auto* layout = widgets.TextStyles->Layout(label.Style, text, settings);
            return layout ? layout->Lines.size() : 1;
        };

        const auto& strings = Engine::GEngine->GetStringTable();
        const auto heading = strings.Get("credits.fonts"_id);
        const size_t headingRows = countRows(heading);
        const auto failed = strings.Get("credits.load_failed"_id);
        const size_t failedRows = m_Licenses[0].empty() || m_Licenses[1].empty() ? countRows(failed) : 0;
        const bool bMeasure = settings.MaxWidthPx != m_LayoutWidthPx || metrics->GetGeneration() != m_FontGeneration;
        const auto measureLicense = [&](License& license)
        {
            size_t count = license.empty() ? failedRows : 0;
            for (auto& line : license)
            {
                if (bMeasure)
                {
                    line.WrappedRows = countRows(line.Text);
                }
                count += line.WrappedRows;
            }
            return count;
        };
        const size_t secondFileRow = headingRows + measureLicense(m_Licenses[0]);
        const CreditRows rows{rowPx, frame.SpacingPx, headingRows, secondFileRow,
                              secondFileRow + measureLicense(m_Licenses[1])};
        m_LayoutWidthPx = settings.MaxWidthPx;
        m_FontGeneration = metrics->GetGeneration();

        const UiScrollListDesc desc{
            .Id = MakeMenuId(EMenuScreen::Credits, 1),
            .ViewRectPx = view,
            .ContentHeightPx = rows.TopPx(rows.TotalRows),
            .WheelStepPx = rowPx * 3,
        };
        // 窓を広げた直後も、末尾より下の空白を描かない。
        m_Scroll.OffsetPx = std::min(m_Scroll.OffsetPx, std::max(0.0f, desc.ContentHeightPx - view.Height));
        UiScrollListScope scroll(widgets, context.Interaction, desc, m_Scroll);
        UiWidgetId lastSection = kInvalidUiWidgetId;
        if (!m_Licenses[0].empty() || !m_Licenses[1].empty())
        {
            lastSection = RegisterSections(context, frame, scroll, rows, m_bNeedsInitialFocus);
        }

        size_t firstRow = 0;
        const auto drawLine = [&](Container::AnsiStringView text, size_t lineRows)
        {
            const float height = static_cast<float>(lineRows) * rowPx;
            const auto box = scroll.ContentToScreen({frame.SpacingPx, rows.TopPx(firstRow), textWidth, height});
            if (!text.empty() && box.Bottom() > view.Y && box.Y < view.Bottom())
            {
                DrawLabel(widgets, box, text, label);
            }
            firstRow += lineRows;
        };

        label.ColorLinear = {0.95f, 0.85f, 0.55f, 1.0f};
        drawLine(heading, headingRows);
        label.ColorLinear = {1.0f, 1.0f, 1.0f, 1.0f};
        for (const auto& license : m_Licenses)
        {
            if (license.empty())
            {
                drawLine(failed, failedRows);
            }
            for (const auto& line : license)
            {
                drawLine(line.Text, line.WrappedRows);
            }
        }
        return lastSection;
    }

    void CreditsScreen::OnTick(const UiScreenTickContext& context)
    {
        const auto frame = DrawMenuFrame(context, EMenuScreen::Credits, "credits.title"_id, false);
        auto& drawList = context.Widgets.DrawList;
        const auto previousLayer = drawList.GetLayer();
        drawList.SetLayer(UiLayer::Screen);
        const UiWidgetId lastSection = DrawCredits(context, frame);
        drawList.SetLayer(previousLayer);

        if (lastSection == kInvalidUiWidgetId && context.bIsTop && context.Interaction.GetFocus() != frame.BackId)
        {
            context.Interaction.SetFocus(frame.BackId);
        }
        if (DrawMenuBack(context, frame, lastSection))
        {
            m_Choice = EChoice::Back;
        }
    }

    bool CreditsScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Cancel)
        {
            return false;
        }
        m_Choice = EChoice::Back;
        return true;
    }
} // namespace Game::UI
