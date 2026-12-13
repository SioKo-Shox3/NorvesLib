#if defined(NORVES_ENABLE_IMGUI)

#include "TuningImGuiView.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Debug/TuningRegistry.h"
#include <cfloat>
#include <climits>

#include "imgui.h"

namespace Game::Debug
{
    namespace
    {
        using NorvesLib::Core::Container::String;
        using NorvesLib::Debug::TuningGroup;
        using NorvesLib::Debug::TuningItem;
        using NorvesLib::Debug::TuningType;

        String SliderFormat(const char* number, const String& unit)
        {
            String format(number);
            if (!unit.empty())
            {
                format += ' ';
                for (char ch : unit)
                {
                    // 単位の % は書式指定として解釈させない。
                    if (ch == '%')
                    {
                        format += '%';
                    }
                    format += ch;
                }
            }
            return format;
        }

        bool DrawFloatSlider(const TuningItem& item, float* values, int count)
        {
            constexpr auto flags = ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat;
            const String format = SliderFormat("%.6g", item.Unit);
            // ImGui のスライダーは型の上下限の半分までしか扱えない。超える範囲は倍精度で編集する。
            if (item.Min < -FLT_MAX / 2 || item.Max > FLT_MAX / 2)
            {
                double wide[3]{};
                for (int i = 0; i < count; ++i)
                {
                    wide[i] = values[i];
                }
                if (!ImGui::SliderScalarN("##value", ImGuiDataType_Double, wide, count, &item.Min, &item.Max,
                                          format.c_str(), flags))
                {
                    return false;
                }
                for (int i = 0; i < count; ++i)
                {
                    values[i] = static_cast<float>(wide[i]);
                }
                return true;
            }

            const float min = static_cast<float>(item.Min);
            const float max = static_cast<float>(item.Max);
            if (count == 1)
            {
                return ImGui::SliderFloat("##value", values, min, max, format.c_str(), flags);
            }
            return ImGui::SliderFloat3("##value", values, min, max, format.c_str(), flags);
        }

        void DrawIntSlider(const TuningItem& item)
        {
            const int min = static_cast<int>(item.Min);
            const int max = static_cast<int>(item.Max);
            if (min < INT_MIN / 2 || max > INT_MAX / 2)
            {
                const ImS64 wideMin = min;
                const ImS64 wideMax = max;
                ImS64 value = *item.Int.Value;
                if (ImGui::SliderScalar("##value", ImGuiDataType_S64, &value, &wideMin, &wideMax,
                                        SliderFormat("%lld", item.Unit).c_str(), ImGuiSliderFlags_AlwaysClamp))
                {
                    *item.Int.Value = static_cast<int32_t>(value);
                }
                return;
            }
            ImGui::SliderInt("##value", item.Int.Value, min, max, SliderFormat("%d", item.Unit).c_str(),
                             ImGuiSliderFlags_AlwaysClamp);
        }

        void DrawItem(const TuningItem& item)
        {
            bool bModified = false;
            switch (item.Type)
            {
            case TuningType::Float:
                DrawFloatSlider(item, item.Float.Value, 1);
                bModified = *item.Float.Value != item.Float.DefaultValue;
                break;
            case TuningType::Int:
                DrawIntSlider(item);
                bModified = *item.Int.Value != item.Int.DefaultValue;
                break;
            case TuningType::Bool:
                ImGui::Checkbox("##value", item.Bool.Value);
                bModified = *item.Bool.Value != item.Bool.DefaultValue;
                break;
            case TuningType::Vector3:
            case TuningType::Color:
            {
                auto& value = *item.Vector.Value;
                float components[] = {value.x, value.y, value.z};
                const bool bChanged = item.Type == TuningType::Color
                    ? ImGui::ColorEdit3("##value", components, ImGuiColorEditFlags_Float)
                    : DrawFloatSlider(item, components, 3);
                if (bChanged)
                {
                    value = {components[0], components[1], components[2]};
                }
                bModified = value != item.Vector.DefaultValue;
                break;
            }
            }

            // 編集中に印が変わっても操作欄の ID は変えない。
            ImGui::SameLine();
            ImGui::Text("%s%s", bModified ? "* " : "", item.Name.c_str());
        }

        void DrawGroup(TuningGroup& group)
        {
            if (ImGui::Button("既定へ戻す"))
            {
                group.ResetToDefaults();
            }
            ImGui::SameLine();
            if (ImGui::Button("保存"))
            {
                group.Save();
            }
            ImGui::SameLine();
            if (ImGui::Button("再読込"))
            {
                group.Reload();
            }
            if (!group.GetLastResult().empty())
            {
                ImGui::TextUnformatted(group.GetLastResult().c_str());
            }

            for (size_t i = 0; i < group.GetItemCount(); ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                DrawItem(group.GetItem(i));
                ImGui::PopID();
            }
        }
    } // 無名名前空間

    void TuningImGuiView::OnImGui()
    {
        ImGui::SetNextWindowSize(ImVec2(520.0f, 360.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("調整値") && m_pRegistry != nullptr)
        {
            if (m_pRegistry->GetGroupCount() == 0)
            {
                ImGui::TextUnformatted("登録された調整値はありません");
            }
            else
            {
                ImGui::TextDisabled("* は既定値と異なる項目です");
            }
            for (size_t i = 0; i < m_pRegistry->GetGroupCount(); ++i)
            {
                TuningGroup& group = *m_pRegistry->GetGroup(i);
                ImGui::PushID(group.GetName().c_str());
                if (ImGui::CollapsingHeader(group.GetName().c_str()))
                {
                    DrawGroup(group);
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }
} // 名前空間 Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI
