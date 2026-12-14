#if defined(NORVES_ENABLE_IMGUI)

// 「デバッグ表示」の ImGui の窓（可視化の切り替え・シミュレーションのポーズと 1 歩・フリーカメラの切り替え）

#include "DebugVisImGuiView.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Debug/DebugVisFlags.h"
#include "Core/Public/Engine/ApplicationProcessor.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"
#include "DebugCameraOverride.h"

#include "imgui.h"

namespace Game::Debug
{

    void DebugVisImGuiView::OnImGui()
    {
        if (!ImGui::Begin("デバッグ表示"))
        {
            // 畳んでいる間は中身を飛ばす
            ImGui::End();
            return;
        }

        // 可視化の切り替え（表の行ごと。各機能は有効なときだけ描く）
        ImGui::SeparatorText("可視化");
        NorvesLib::Debug::VisFlagSet& visFlags = NorvesLib::Core::GEngine.GetDebugDraw().GetVisFlags();
        for (const NorvesLib::Debug::VisFlagInfo& info : NorvesLib::Debug::GetVisFlagTable())
        {
            ImGui::PushID(info.Id);
            bool bEnabled = visFlags.IsEnabled(info.Flag);
            if (ImGui::Checkbox(info.Label, &bEnabled))
            {
                visFlags.SetEnabled(info.Flag, bEnabled);
            }
            ImGui::PopID();
        }

        // シミュレーションのポーズとコマ送り（ポーズ中は 1 歩ごとに固定ステップを 1 つ進める）
        ImGui::SeparatorText("シミュレーション");
        NorvesLib::Core::Engine::ApplicationProcessor& processor =
            NorvesLib::Core::Engine::ApplicationProcessor::GetInstance();
        bool bPaused = processor.IsSimulationStepPaused();
        if (ImGui::Checkbox("ポーズ（F6）", &bPaused))
        {
            processor.SetSimulationStepPaused(bPaused);
        }
        if (processor.IsSimulationStepPaused())
        {
            if (ImGui::Button("1 歩進める（F7）"))
            {
                (void)processor.RequestSimulationSteps(1);
            }
            ImGui::SameLine();
            ImGui::Text("残りの歩数: %u", processor.GetPendingSimulationSteps());
        }

        // デバッグのフリーカメラ（有効な間だけ主カメラを上書きする）
        if (m_pCameraOverride != nullptr)
        {
            ImGui::SeparatorText("カメラ");
            bool bFreeCamera = m_pCameraOverride->IsEnabled();
            if (ImGui::Checkbox("フリーカメラ（F8）", &bFreeCamera))
            {
                m_pCameraOverride->SetEnabled(bFreeCamera);
            }
        }

        ImGui::End();
    }

} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI
