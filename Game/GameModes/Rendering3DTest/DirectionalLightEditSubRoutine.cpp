// 太陽と露出の調整値をシーンと同期する。ImGui を使うときだけ編集ビューを登録する。

#include "DirectionalLightEditSubRoutine.h"
#include "Core/Public/Debug/TuningRegistry.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Rendering/SkyAtmosphere.h"

#if defined(NORVES_ENABLE_IMGUI)
#include "imgui.h"
#endif

namespace Game::GameModes
{
    namespace
    {
        using NorvesLib::Core::Rendering::SkySunMinAltitudeDegrees;
        // 仰角の上限は LightController のピッチの制限（±89 度）に合わせる。
        constexpr float kMaxAltitudeDegrees = 89.0f;
        constexpr float kMinAzimuthDegrees = -180.0f;
        constexpr float kMaxAzimuthDegrees = 180.0f;
        constexpr float kMinExposureEV100 = 6.0f;
        constexpr float kMaxExposureEV100 = 17.0f;

#if defined(NORVES_ENABLE_IMGUI)
        float ClampSliderInput(const NorvesLib::Debug::TuningGroup* group, const char* name, float value)
        {
            const auto* item = group ? group->FindItem(name) : nullptr;
            return item ? static_cast<float>(group->ClampInput(*item, value)) : value;
        }
#endif
    } // 無名名前空間

#if defined(NORVES_ENABLE_IMGUI)
    void DirectionalLightEditView::OnImGui()
    {
        // 初期サイズ/位置(初回のみ)。フォントサイズ(解像度連動の DPI スケールが乗って
        // いる)基準で決め、低解像度でも極端に小さくならないようにする。以後はユーザーの
        // リサイズ/移動を尊重する(ImGuiCond_FirstUseEver)。
        const float fontSize = ImGui::GetFontSize();
        ImGui::SetNextWindowSize(ImVec2(fontSize * 22.0f, fontSize * 15.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(fontSize * 2.0f, fontSize * 2.0f), ImGuiCond_FirstUseEver);

        // ウィンドウは常に開く。Begin が false(折りたたみ等)なら End して即座に抜ける。
        if (!ImGui::Begin("空の太陽"))
        {
            ImGui::End();
            return;
        }

        // 操作が借用解除済み(null)なら操作 UI は出さない(ウィンドウ枠のみ)。
        if (m_pController != nullptr)
        {
            // 仰角・方位(度)。矢印キーと同じ操作の角度へ書く。
            float altitude = 0.0f;
            float azimuth = 0.0f;
            ConvertLightControllerAnglesToSkySun(m_pController->GetYaw(), m_pController->GetPitch(),
                                                 altitude, azimuth);
            const bool bAltitudeChanged = ImGui::SliderFloat("仰角 (度)", &altitude,
                                                            SkySunMinAltitudeDegrees, kMaxAltitudeDegrees);
            const bool bAzimuthChanged = ImGui::SliderFloat("方位 (度)", &azimuth,
                                                           kMinAzimuthDegrees, kMaxAzimuthDegrees);
            if (bAltitudeChanged)
            {
                altitude = ClampSliderInput(m_pSunGroup, "altitude", altitude);
            }
            if (bAzimuthChanged)
            {
                azimuth = ClampSliderInput(m_pSunGroup, "azimuth", azimuth);
            }
            if (bAltitudeChanged || bAzimuthChanged)
            {
                float yaw = 0.0f;
                float pitch = 0.0f;
                ConvertSkySunToLightControllerAngles(altitude, azimuth, yaw, pitch);
                m_pController->SetDirection(yaw, pitch);
            }
        }

        // 自動露出。切ると下の手動露出(EV100)で明るさを合わせる。手動露出の値は、自動のときも
        // 最初の測定が出るまでの露出に使われる。
        if (m_pAutoExposure != nullptr)
        {
            ImGui::Checkbox("自動露出", m_pAutoExposure);
        }
        // アンチエイリアシング。切ると FXAA になる。
        if (m_pTemporalAA != nullptr)
        {
            ImGui::Checkbox("TAA（切ると FXAA）", m_pTemporalAA);
        }
        // レンズの効果（画面の端ほど強い色収差と、明るいブルームに浮くレンズダート）。
        if (m_pLensEffects != nullptr)
        {
            ImGui::Checkbox("レンズの効果（色収差・ダート）", m_pLensEffects);
        }
        // 見た目の3D LUT（暖かみのある映画調）。
        if (m_pLookLut != nullptr)
        {
            ImGui::Checkbox("見た目のLUT（暖かみのある映画調）", m_pLookLut);
        }
        // 自動露出の測定(RenderThread が読み戻した値)。手動のときも測定は続くので表示する。
        if (m_pAutoExposureMeasurement != nullptr)
        {
            if (m_pAutoExposureMeasurement->bValid)
            {
                ImGui::Text("目標 EV100: %.2f", m_pAutoExposureMeasurement->TargetEV100);
                ImGui::Text("順応後 EV100: %.2f", m_pAutoExposureMeasurement->AdaptedEV100);
            }
            else
            {
                ImGui::TextUnformatted("自動露出の測定はまだありません");
            }
        }
        if (m_pExposureEV100 != nullptr)
        {
            float ev100 = *m_pExposureEV100;
            if (ImGui::SliderFloat("手動露出 EV100", &ev100, kMinExposureEV100, kMaxExposureEV100, "%.1f"))
            {
                *m_pExposureEV100 = ClampSliderInput(m_pExposureGroup, "ev100", ev100);
            }
        }

        ImGui::End();
    }
#endif

    void DirectionalLightEditSubRoutine::Enter(NorvesLib::Core::GameMode::GameModeContext& ctx)
    {
        auto& registry = ctx.EngineRef.GetTuningRegistry();
        if (m_pController != nullptr)
        {
            ConvertLightControllerAnglesToSkySun(m_pController->GetYaw(), m_pController->GetPitch(),
                                                 m_SunTuning.AltitudeDegrees, m_SunTuning.AzimuthDegrees);
            m_PreviousSunTuning = m_SunTuning;

            m_pSunGroup = registry.RegisterGroup("sun");
            if (m_pSunGroup != nullptr)
            {
                m_pSunGroup->SetLabel("太陽");
                m_pSunGroup->Float("altitude", &m_SunTuning.AltitudeDegrees,
                                   SkySunMinAltitudeDegrees, kMaxAltitudeDegrees, "度", "仰角");
                m_pSunGroup->Float("azimuth", &m_SunTuning.AzimuthDegrees,
                                   kMinAzimuthDegrees, kMaxAzimuthDegrees, "度", "方位");
                if (m_pSunGroup->GetLastResult().empty())
                {
                    // ファイルがなければ、登録時の丸めで起動指定の仰角（最大 90 度）を変えない。
                    m_SunTuning = m_PreviousSunTuning;
                }
                else
                {
                    SyncSunTuning();
                }
            }
        }

        if (m_pExposureEV100 != nullptr || m_pAutoExposure != nullptr)
        {
            m_pExposureGroup = registry.RegisterGroup("exposure");
            if (m_pExposureGroup != nullptr)
            {
                m_pExposureGroup->SetLabel("露出");
                if (m_pExposureEV100 != nullptr)
                {
                    const float startupEV100 = *m_pExposureEV100;
                    m_pExposureGroup->Float("ev100", m_pExposureEV100, kMinExposureEV100, kMaxExposureEV100,
                                            "EV", "手動露出 EV100");
                    // ファイルがないときは読み込み結果が空。登録時に範囲外の起動指定が丸められるので戻す。
                    if (m_pExposureGroup->GetLastResult().empty())
                    {
                        *m_pExposureEV100 = startupEV100;
                    }
                }
                if (m_pAutoExposure != nullptr)
                {
                    m_pExposureGroup->Bool("auto", m_pAutoExposure, "自動露出");
                }
            }
        }

#if defined(NORVES_ENABLE_IMGUI)
        m_View.SetTuningGroups(m_pSunGroup, m_pExposureGroup);
        if (m_bShowView)
        {
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_View);
        }
#endif
    }

    void DirectionalLightEditSubRoutine::Tick(NorvesLib::Core::GameMode::GameModeContext&, float)
    {
        if (m_pSunGroup != nullptr)
        {
            SyncSunTuning();
        }
    }

    void DirectionalLightEditSubRoutine::SyncSunTuning()
    {
        // 登録簿から変更が届いたときだけ向きを設定し、矢印キーや既存のスライダーの操作を残す。
        if (m_SunTuning.AltitudeDegrees != m_PreviousSunTuning.AltitudeDegrees ||
            m_SunTuning.AzimuthDegrees != m_PreviousSunTuning.AzimuthDegrees)
        {
            float yaw = 0.0f;
            float pitch = 0.0f;
            ConvertSkySunToLightControllerAngles(m_SunTuning.AltitudeDegrees, m_SunTuning.AzimuthDegrees, yaw, pitch);
            m_pController->SetDirection(yaw, pitch);
        }
        else
        {
            ConvertLightControllerAnglesToSkySun(m_pController->GetYaw(), m_pController->GetPitch(),
                                                 m_SunTuning.AltitudeDegrees, m_SunTuning.AzimuthDegrees);
        }
        m_PreviousSunTuning = m_SunTuning;
    }

    void DirectionalLightEditSubRoutine::Leave(NorvesLib::Core::GameMode::GameModeContext& ctx)
    {
        auto& registry = ctx.EngineRef.GetTuningRegistry();
#if defined(NORVES_ENABLE_IMGUI)
        m_View.SetTuningGroups(nullptr, nullptr);
#endif
        registry.UnregisterGroup(m_pExposureGroup);
        m_pExposureGroup = nullptr;
        registry.UnregisterGroup(m_pSunGroup);
        m_pSunGroup = nullptr;
#if defined(NORVES_ENABLE_IMGUI)
        if (m_bShowView)
        {
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_View);
        }
#endif
    }

} // namespace Game::GameModes
