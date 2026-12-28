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
        using NorvesLib::Debug::TuningRegistry;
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

        void ApplyFloatEdits(const TuningGroup& group, const TuningItem& item, float* values, const auto* edited, int count)
        {
            // 複数成分の欄は変更の有無だけを返す。触れていない成分は範囲外でも元の値を保つ。
            for (int i = 0; i < count; ++i)
            {
                if (count == 1 || edited[i] != values[i])
                {
                    values[i] = static_cast<float>(group.ClampInput(item, edited[i]));
                }
            }
        }

        bool DrawFloatSlider(const TuningGroup& group, const TuningItem& item, float* values, int count)
        {
            constexpr auto flags = ImGuiSliderFlags_NoRoundToFormat;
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
                ApplyFloatEdits(group, item, values, wide, count);
                return true;
            }

            const float min = static_cast<float>(item.Min);
            const float max = static_cast<float>(item.Max);
            float edited[3]{};
            for (int i = 0; i < count; ++i)
            {
                edited[i] = values[i];
            }
            const bool bChanged = count == 1
                ? ImGui::SliderFloat("##value", edited, min, max, format.c_str(), flags)
                : ImGui::SliderFloat3("##value", edited, min, max, format.c_str(), flags);
            if (bChanged)
            {
                ApplyFloatEdits(group, item, values, edited, count);
            }
            return bChanged;
        }

        void DrawIntSlider(const TuningGroup& group, const TuningItem& item)
        {
            const int min = static_cast<int>(item.Min);
            const int max = static_cast<int>(item.Max);
            if (min < INT_MIN / 2 || max > INT_MAX / 2)
            {
                const ImS64 wideMin = min;
                const ImS64 wideMax = max;
                ImS64 value = *item.Int.Value;
                if (ImGui::SliderScalar("##value", ImGuiDataType_S64, &value, &wideMin, &wideMax,
                                        SliderFormat("%lld", item.Unit).c_str()))
                {
                    *item.Int.Value = static_cast<int32_t>(group.ClampInput(item, static_cast<double>(value)));
                }
                return;
            }
            int value = *item.Int.Value;
            if (ImGui::SliderInt("##value", &value, min, max, SliderFormat("%d", item.Unit).c_str()))
            {
                *item.Int.Value = static_cast<int32_t>(group.ClampInput(item, value));
            }
        }

        bool DrawItem(const TuningGroup& group, const TuningItem& item)
        {
            bool bChanged = false;
            bool bModified = false;
            switch (item.Type)
            {
            case TuningType::Float:
            {
                float value = *item.Float.Value;
                if (DrawFloatSlider(group, item, &value, 1) && value != *item.Float.Value)
                {
                    *item.Float.Value = value;
                    bChanged = true;
                }
                bModified = *item.Float.Value != item.Float.DefaultValue;
                break;
            }
            case TuningType::Int:
            {
                const int32_t previous = *item.Int.Value;
                DrawIntSlider(group, item);
                bChanged = *item.Int.Value != previous;
                bModified = *item.Int.Value != item.Int.DefaultValue;
                break;
            }
            case TuningType::Bool:
            {
                bChanged = ImGui::Checkbox("##value", item.Bool.Value);
                bModified = *item.Bool.Value != item.Bool.DefaultValue;
                break;
            }
            case TuningType::Vector3:
            case TuningType::Color:
            {
                auto& value = *item.Vector.Value;
                float components[] = {value.x, value.y, value.z};
                if (item.Type == TuningType::Color)
                {
                    // HDR を有効にして ImGui では成分を 0〜1 に丸めず、登録簿の ClampInput で範囲外の値を丸めて警告する。
                    // HSV や色選択画面では範囲外の値が別の色に変わってしまうため、RGB の数値入力とドラッグだけを許す。
                    constexpr auto flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_DisplayRGB |
                                           ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_NoOptions |
                                           ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoDragDrop |
                                           ImGuiColorEditFlags_HDR;
                    float edited[] = {value.x, value.y, value.z};
                    bChanged = ImGui::ColorEdit3("##value", edited, flags);
                    if (bChanged)
                    {
                        ApplyFloatEdits(group, item, components, edited, 3);
                    }
                }
                else
                {
                    bChanged = DrawFloatSlider(group, item, components, 3);
                }
                if (bChanged)
                {
                    const NorvesLib::Math::Vector3 edited{components[0], components[1], components[2]};
                    bChanged = value != edited;
                    value = edited;
                }
                bModified = value != item.Vector.DefaultValue;
                break;
            }
            }

            // 編集中に印が変わっても操作欄の ID は変えない。
            ImGui::SameLine();
            const String& label = item.Label.empty() ? item.Name : item.Label;
            ImGui::Text("%s%s", bModified ? "* " : "", label.c_str());
            return bChanged;
        }

        void DrawGroup(const TuningRegistry& registry, TuningGroup& group)
        {
            ImGui::Text("保存先  %s", group.GetPath().c_str());
            ImGui::SetItemTooltip("%s", group.GetPath().c_str());
            // 操作中にグループが解除されることがあるので、描画を終えてから実行する。
            const bool bReset = ImGui::Button(group.HasSource() ? "読み込んだときの値へ戻す" : "既定へ戻す");
            ImGui::SameLine();
            const bool bSave = ImGui::Button("保存");
            ImGui::SameLine();
            ImGui::BeginDisabled(!group.CanReload());
            const bool bReload = ImGui::Button("再読込");
            ImGui::EndDisabled();
            if (!group.GetLastResult().empty())
            {
                ImGui::TextWrapped("%s", group.GetLastResult().c_str());
            }

            bool bChanged = false;
            for (size_t i = 0; i < group.GetItemCount(); ++i)
            {
                const auto& item = group.GetItem(i);
                ImGui::PushID(item.Name.c_str());
                if (DrawItem(group, item))
                {
                    bChanged = true;
                }
                ImGui::PopID();
            }
            if (bChanged)
            {
                const uint64_t revision = registry.GetGroupListRevision();
                group.NotifyChanged();
                if (registry.GetGroupListRevision() != revision)
                {
                    return;
                }
            }

            if (bReset)
            {
                group.ResetToDefaults();
            }
            else if (bSave)
            {
                group.Save();
            }
            else if (bReload)
            {
                group.Reload();
            }
        }
    } // 無名名前空間

    void TuningImGuiView::OnImGui()
    {
        ImGui::SetNextWindowSize(ImVec2(520.0f, 560.0f), ImGuiCond_FirstUseEver);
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
                const uint64_t revision = m_pRegistry->GetGroupListRevision();
                TuningGroup& group = *m_pRegistry->GetGroup(i);
                ImGui::PushID(group.GetName().c_str());
                const String& label = group.GetLabel().empty() ? group.GetName() : group.GetLabel();
                // 見出しの表示名が変わっても、グループごとの開閉状態を保つ。
                if (ImGui::CollapsingHeader((label + "###group").c_str()))
                {
                    DrawGroup(*m_pRegistry, group);
                }
                ImGui::PopID();
                // 登録し直されたグループの ID を同じフレームで二度描かない。
                if (m_pRegistry->GetGroupListRevision() != revision)
                {
                    break;
                }
            }
        }
        ImGui::End();
    }
} // 名前空間 Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI
