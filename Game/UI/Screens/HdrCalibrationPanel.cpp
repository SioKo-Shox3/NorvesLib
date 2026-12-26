// トーンマップで描く灰色とピークの模様を、UI の白と並べて表示する。
#include "HdrCalibrationPanel.h"
#include "DisplaySettingsModel.h"
#include "MenuScreenLayout.h"
#include "Engine/Engine.h"
#include "Rendering/HdrTestPattern.h"
#include "Text/StringTable.h"
#include "UI/UiControls.h"
#include "UI/UiDrawList.h"
#include "UI/UiSystem.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        constexpr auto kScreen = EMenuScreen::HdrCalibration;
        constexpr auto kWhite = MakeMenuId(kScreen, 1);
        constexpr auto kPeak = MakeMenuId(kScreen, 2);
        constexpr auto kOk = MakeMenuId(kScreen, 3);
        constexpr auto kReset = MakeMenuId(kScreen, 4);
        constexpr auto kCancel = MakeMenuId(kScreen, 5);
        constexpr char kPrompt[] = "interaction_prompt";

        void DrawBlack(const UiWidgetContext& widgets, const UiRect& rect)
        {
            DrawPanel(widgets, rect, {0, 0, 0, 1});
        }

        void DrawBackground(const UiWidgetContext& widgets, const UiRect& viewport,
                            const UiRect& gray, const UiRect& peak)
        {
            float top = 0.0f;
            for (const auto& hole : {gray, peak})
            {
                DrawBlack(widgets, UiRect::FromEdges(0, top, viewport.Width, hole.Y));
                DrawBlack(widgets, UiRect::FromEdges(0, hole.Y, hole.X, hole.Bottom()));
                DrawBlack(widgets, UiRect::FromEdges(hole.Right(), hole.Y, viewport.Width, hole.Bottom()));
                top = hole.Bottom();
            }
            DrawBlack(widgets, UiRect::FromEdges(0, top, viewport.Width, viewport.Height));
        }

        void SetPattern(const UiRect& viewport, const UiRect& gray, const UiRect& outer, const UiRect& inner,
                        const DisplaySettingsModel& display)
        {
            Rendering::HdrTestPattern pattern;
            const auto add = [&](const UiRect& rect, float nits)
            {
                pattern.Rects[pattern.RectCount++] = {
                    rect.X / viewport.Width, rect.Y / viewport.Height,
                    rect.Right() / viewport.Width, rect.Bottom() / viewport.Height, nits};
            };
            // UI の白は設定の反映を待つ。ピークの内側は操作した値をすぐに見せる。
            add(gray, 0.18f * display.GetHdrStatus().PaperWhiteNits);
            add(outer, Rendering::HdrTestPattern::MaxNits);
            add(inner, display.GetCalibrationPeakNits());
            Engine::GEngine->GetRenderWorld().SetExtensionData(Rendering::kHdrTestPatternKey, pattern);
        }
    } // namespace

    void HdrCalibrationPanel::Begin(DisplaySettingsModel& display)
    {
        display.BeginHdrCalibration();
        if (!display.IsCalibratingHdr())
        {
            return;
        }
        m_bNeedsInitialFocus = true;
        // 操作案内は画面の描画後に追加される。HUD 全体のフェードでは最初の数フレームが残る。
        auto& channels = Engine::GEngine->GetUiSystem().GetHudChannels();
        m_bRestorePrompt = channels.FindPolicy(kPrompt) && channels.IsVisible(kPrompt);
        if (m_bRestorePrompt)
        {
            channels.SetVisible(kPrompt, false);
        }
    }

    void HdrCalibrationPanel::End(DisplaySettingsModel& display, bool bCommit)
    {
        auto& engine = *Engine::GEngine;
        engine.GetRenderWorld().RemoveExtensionData(Rendering::kHdrTestPatternKey.Name);
        if (m_bRestorePrompt)
        {
            engine.GetUiSystem().GetHudChannels().SetVisible(kPrompt, true);
            m_bRestorePrompt = false;
        }
        display.EndHdrCalibration(bCommit);
    }

    HdrCalibrationPanel::Result HdrCalibrationPanel::Draw(const UiScreenTickContext& context, DisplaySettingsModel& display)
    {
        const auto& source = context.Widgets;
        auto& list = source.DrawList;
        const auto previousLayer = list.GetLayer();
        // 下の画面とミニマップが先に積んだ板は、模様の部分だけ黒で隠すことができない。
        list.Reset();
        list.SetLayer(UiLayer::Screen);
        const auto viewport = source.Scale.GetViewportRect();
        const auto& fade = Engine::GEngine->GetUiSystem().GetFade();
        if (!context.bIsTop || viewport.IsEmpty() || fade.IsVisible() || fade.IsRunning())
        {
            Engine::GEngine->GetRenderWorld().RemoveExtensionData(Rendering::kHdrTestPatternKey.Name);
            DrawBlack(source, viewport);
            list.SetLayer(previousLayer);
            m_bNeedsInitialFocus = true;
            return Result::None;
        }

        // 文字も含めて同じ倍率で収め、黒い板と模様には同じ整数座標を使う。
        constexpr float width = 820.0f;
        constexpr float height = 480.0f;
        const float fit = std::min({source.Scale.GetUiScale(), viewport.Width / width, viewport.Height / height});
        UiScaleModel scale = source.Scale;
        scale.SetUserScale(fit * kUiReferenceHeightPx / viewport.Height);
        const UiWidgetContext widgets{list, scale, source.Atlas, source.TextStyles, source.InlineIcons};
        const auto box = [&](float x, float y, float w, float h)
        {
            return UiScaleModel::SnapRect({(viewport.Width - width * fit) * 0.5f + x * fit,
                                           (viewport.Height - height * fit) * 0.5f + y * fit, w * fit, h * fit});
        };
        const auto gray = box(24, 78, 100, 100);
        const auto white = box(132, 78, 100, 100);
        const auto outer = box(60, 230, 136, 136);
        const auto inner = box(94, 264, 68, 68);
        DrawBackground(widgets, viewport, gray, outer);
        DrawPanel(widgets, white, {1, 1, 1, 1});

        auto& interaction = context.Interaction;
        const UiWidgetId ids[]{kWhite, kPeak, kOk, kReset, kCancel};
        SetMenuInitialFocus(context, ids, kWhite, m_bNeedsInitialFocus);
        const auto& strings = Engine::GEngine->GetStringTable();
        const UiControlDesc whiteSlider{.Id = kWhite, .RectPx = box(260, 158, 536, 42), .NavDown = kPeak};
        const UiControlDesc peakSlider{.Id = kPeak, .RectPx = box(260, 328, 536, 42), .NavUp = kWhite, .NavDown = kOk};
        const UiControlDesc ok{.Id = kOk, .RectPx = box(24, 404, 244, 56), .NavUp = kPeak, .NavDown = kReset,
                               .NavRight = kReset};
        const UiControlDesc reset{.Id = kReset, .RectPx = box(288, 404, 244, 56), .NavUp = kOk, .NavDown = kCancel,
                                  .NavLeft = kOk, .NavRight = kCancel};
        const UiControlDesc cancel{.Id = kCancel, .RectPx = box(552, 404, 244, 56), .NavUp = kReset, .NavLeft = kReset};

        const auto button = [&](const UiControlDesc& control, Identity key)
        {
            list.PushClipRect(control.RectPx);
            const bool bActivated = DrawButton(widgets, interaction, control, strings.Get(key));
            list.PopClipRect();
            return bActivated;
        };
        const bool bCommit = button(ok, "common.ok"_id);
        const bool bReset = button(reset, "settings.hdr.calibration.reset"_id);
        const bool bCancel = button(cancel, "settings.hdr.calibration.cancel"_id);
        if (bReset && !bCancel && !bCommit)
        {
            display.ResetHdrCalibration();
            display.Flush();
        }

        constexpr UiSliderRange whiteRange{Engine::MinPaperWhiteNits, Engine::MaxPaperWhiteNits, 5.0f};
        // OS の白が手動の範囲外でも、操作するまでは自動のまま保つ。
        float paper = std::clamp(display.GetCalibrationPaperWhiteNits(), whiteRange.Min, whiteRange.Max);
        if (DrawSlider(widgets, interaction, whiteSlider, whiteRange, paper))
        {
            display.SetCalibrationPaperWhiteNits(std::round(paper));
        }
        const float paperNits = display.GetCalibrationPaperWhiteNits();
        const float minPeakNits = std::max(Engine::MinPeakNits, paperNits);
        const float low = std::log2(minPeakNits);
        const float high = std::log2(Engine::MaxPeakNits);
        const UiSliderRange peakRange{low, high, (high - low) / 120.0f};
        float peak = std::log2(std::clamp(display.GetCalibrationPeakNits(), Engine::MinPeakNits, Engine::MaxPeakNits));
        if (DrawSlider(widgets, interaction, peakSlider, peakRange, peak))
        {
            const float nits = std::exp2(peak);
            const float unit = nits >= 1000.0f ? 10.0f : 1.0f;
            display.SetCalibrationPeakNits(std::round(nits / unit) * unit);
        }

        // UI の最小倍率よりも小さく収める窓では、文字を隣の部品へはみ出させない。
        const auto text = [&](const UiRect& rect, Container::AnsiStringView value, const UiLabelParams& params)
        {
            list.PushClipRect(rect);
            DrawLabel(widgets, rect, value, params);
            list.PopClipRect();
        };
        UiLabelParams title;
        title.Align = TextAlign::Center;
        title.VerticalAlign = 0.5f;
        title.ColorLinear = GetDefaultUiControlStyle().AccentColorLinear;
        text(box(24, 8, 772, 40), strings.Get("settings.hdr.calibration"_id), title);
        const auto describe = [&](float y, Identity name, Identity hint, float nits)
        {
            UiLabelParams label;
            label.VerticalAlign = 0.5f;
            text(box(260, y, 320, 38), strings.Get(name), label);
            char number[16];
            std::snprintf(number, sizeof(number), "%.0f", nits);
            const TextFormatArg args[]{{{}, number}};
            label.Align = TextAlign::Right;
            text(box(580, y, 216, 38), strings.Format("settings.hdr.white.nits"_id, args), label);
            label.Align = TextAlign::Left;
            label.Style = "caption";
            text(box(260, y + 38, 536, 60), strings.Get(hint), label);
        };
        describe(56, "settings.hdr.calibration.white"_id, "settings.hdr.calibration.white_hint"_id, paperNits);
        describe(226, "settings.hdr.calibration.peak"_id, "settings.hdr.calibration.peak_hint"_id,
                 display.GetCalibrationPeakNits());

        Result result = Result::None;
        if (bCancel || bCommit || !display.CanCalibrateHdr())
        {
            // 模様を外すフレームに背後の映像が一瞬見えるのを防ぐ。
            DrawBlack(widgets, gray);
            DrawBlack(widgets, outer);
            result = bCommit && !bCancel && display.CanCalibrateHdr() ? Result::Commit : Result::Cancel;
        }
        else
        {
            SetPattern(viewport, gray, outer, inner, display);
        }
        list.SetLayer(previousLayer);
        return result;
    }
} // namespace Game::UI
