#pragma once

// Rendering3DTest のシーンが続く間、太陽と露出の調整値を登録する。
// ライトの操作と露出の値はシーンから借り、シーンが終了する前に登録を解除する。
// デバッグ用の ImGui を使うときは「空の太陽」ウィンドウも表示する。

#include "SkySunControl.h"
#include "Core/Public/GameMode/ISubRoutine.h"
#include "Core/Public/Input/LightController.h"
#include "Core/Public/Rendering/AutoExposure.h"

#if defined(NORVES_ENABLE_IMGUI)
#include "ImGuiModule/IImGuiView.h"
#endif

namespace NorvesLib::Debug
{
    class TuningGroup;
}

namespace Game::GameModes
{
#if defined(NORVES_ENABLE_IMGUI)
    /**
     * @brief 空の太陽(仰角/方位)を編集する ImGui ビュー
     *
     * OnImGui() で ImGui ウィンドウを開き、借用した LightController の角度を空の太陽の
     * 仰角・方位として取得/設定する。空の設定への反映は Rendering3DTest の Tick が行う。
     */
    class DirectionalLightEditView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        /**
         * @brief コンストラクタ(LightController を借用)
         * @param controller 空の太陽の操作(非所有・呼び出し側が寿命を持つ)
         * @param exposureEV100 手動露出 EV100 の置き場(非所有・呼び出し側が寿命を持つ)
         * @param autoExposure 自動露出の有無の置き場(非所有・呼び出し側が寿命を持つ)
         * @param autoExposureMeasurement 表示する自動露出の測定(非所有・呼び出し側が寿命を持つ)
         * @param temporalAA TAA の有無の置き場(非所有・呼び出し側が寿命を持つ。切ると FXAA)
         * @param lensEffects 色収差とレンズダートの有無の置き場(非所有・呼び出し側が寿命を持つ)
         * @param lookLut 見た目の3D LUTの有無の置き場(非所有・呼び出し側が寿命を持つ)
         */
        explicit DirectionalLightEditView(NorvesLib::Core::Input::LightController* controller,
                                          float* exposureEV100,
                                          bool* autoExposure,
                                          const NorvesLib::Core::Rendering::AutoExposureMeasurement* autoExposureMeasurement,
                                          bool* temporalAA,
                                          bool* lensEffects,
                                          bool* lookLut)
            : m_pController(controller), m_pExposureEV100(exposureEV100), m_pAutoExposure(autoExposure),
              m_pAutoExposureMeasurement(autoExposureMeasurement), m_pTemporalAA(temporalAA),
              m_pLensEffects(lensEffects), m_pLookLut(lookLut)
        {
        }

        // 登録中だけ太陽と露出のグループを借りる。
        void SetTuningGroups(const NorvesLib::Debug::TuningGroup* sunGroup,
                             const NorvesLib::Debug::TuningGroup* exposureGroup)
        {
            m_pSunGroup = sunGroup;
            m_pExposureGroup = exposureGroup;
        }

        /**
         * @brief このフレームの ImGui UI を構築する(GameThread)
         */
        void OnImGui() override;

        /**
         * @brief ビュー名(デバッグ/ログ用)
         */
        const char* GetViewName() const override
        {
            return "DirectionalLightEdit";
        }

    private:
        // 空の太陽の操作(借用・非所有)
        NorvesLib::Core::Input::LightController* m_pController = nullptr;
        // 手動露出 EV100 の置き場(借用・非所有)。Rendering3DTest の Tick がカメラへ写す。
        float* m_pExposureEV100 = nullptr;
        // 自動露出の有無の置き場(借用・非所有)。Rendering3DTest の Tick がカメラの露出の方式へ写す。
        bool* m_pAutoExposure = nullptr;
        // 自動露出の測定(借用・非所有)。Rendering3DTest の Tick が統計のスナップショットから写す。
        const NorvesLib::Core::Rendering::AutoExposureMeasurement* m_pAutoExposureMeasurement = nullptr;
        // TAA の有無の置き場(借用・非所有)。Rendering3DTest の Tick がカメラのアンチエイリアシングへ写す。
        bool* m_pTemporalAA = nullptr;
        // 色収差とレンズダートの有無の置き場(借用・非所有)。Rendering3DTest の Tick がカメラのレンズ効果へ写す。
        bool* m_pLensEffects = nullptr;
        // 見た目の3D LUTの有無の置き場(借用・非所有)。Rendering3DTest の Tick がカメラの LUT へ写す。
        bool* m_pLookLut = nullptr;
        const NorvesLib::Debug::TuningGroup* m_pSunGroup = nullptr;
        const NorvesLib::Debug::TuningGroup* m_pExposureGroup = nullptr;
    };
#endif

    /**
     * @brief 太陽の角度と露出をシーンの開始時に登録し、終了時に解除する。
     *
     * 太陽の角度はライトの操作と毎フレーム同期し、露出はシーンの値を直接登録する。
     * 編集ビューは表示を指定したときだけ登録し、このサブルーチンが所有する。
     */
    class DirectionalLightEditSubRoutine final : public NorvesLib::Core::GameMode::ISubRoutine
    {
    public:
        /**
         * @brief コンストラクタ(空の太陽の操作を借用)
         * @param controller 空の太陽の操作(非所有・Rendering3DTest が所有)
         * @param exposureEV100 手動露出 EV100 の置き場(非所有・Rendering3DTest が所有)
         * @param autoExposure 自動露出の有無の置き場(非所有・Rendering3DTest が所有)
         * @param autoExposureMeasurement 表示する自動露出の測定(非所有・Rendering3DTest が所有)
         * @param temporalAA TAA の有無の置き場(非所有・Rendering3DTest が所有)
         * @param lensEffects 色収差とレンズダートの有無の置き場(非所有・Rendering3DTest が所有)
         * @param lookLut 見た目の3D LUTの有無の置き場(非所有・Rendering3DTest が所有)
         * @param bShowView ImGui が有効なビルドで「空の太陽」ウィンドウを表示するか
         */
        explicit DirectionalLightEditSubRoutine(NorvesLib::Core::Input::LightController* controller,
                                                float* exposureEV100,
                                                bool* autoExposure,
                                                [[maybe_unused]] const NorvesLib::Core::Rendering::AutoExposureMeasurement*
                                                    autoExposureMeasurement,
                                                [[maybe_unused]] bool* temporalAA,
                                                [[maybe_unused]] bool* lensEffects,
                                                [[maybe_unused]] bool* lookLut,
                                                [[maybe_unused]] bool bShowView)
            :
#if defined(NORVES_ENABLE_IMGUI)
              m_View(controller, exposureEV100, autoExposure, autoExposureMeasurement, temporalAA, lensEffects, lookLut),
              m_bShowView(bShowView),
#endif
              m_pController(controller), m_pExposureEV100(exposureEV100), m_pAutoExposure(autoExposure)
        {
        }

        /**
         * @brief 太陽と露出の調整値を登録し、表示の指定があれば編集ビューも登録する
         */
        void Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;

        /**
         * @brief 太陽の調整値とライトの向きを同期する
         */
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;

        /**
         * @brief 調整値の登録を解除してから、登録した編集ビューを外す
         */
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx) override;

        /**
         * @brief デバッグ用の名前
         */
        const char* DebugName() const override
        {
            return "DirectionalLightEditSubRoutine";
        }

    private:
        void SyncSunTuning();

#if defined(NORVES_ENABLE_IMGUI)
        DirectionalLightEditView m_View;
        const bool m_bShowView;
#endif

        // ライトの操作と露出の値を Rendering3DTest から借りる。
        NorvesLib::Core::Input::LightController* m_pController;
        float* m_pExposureEV100;
        bool* m_pAutoExposure;

        SkySunTuning m_SunTuning;
        SkySunTuning m_PreviousSunTuning;
        NorvesLib::Debug::TuningGroup* m_pSunGroup = nullptr;
        NorvesLib::Debug::TuningGroup* m_pExposureGroup = nullptr;
    };

} // namespace Game::GameModes
