#pragma once

// ---------------------------------------------------------------------------
// どのシーンでも使えるデバッグのフリーカメラ
//
// 新しいカメラは作らず、FreeFlyCameraController で姿勢を持ち、有効な間だけ入力を消費して主カメラの位置と向きを上書きする。
// 無効のときは何も変えない（入力の登録もしない）。シーンが自由飛行のカメラ（FreeCameraRig）を持っていても、こちらが
// 高い順位で移動と視点の入力（移動のキーの押下・マウス・ゲームパッドのスティック）を消費し、有効にするときに下の受け手の
// 押下を離した扱いにするので二重に動かない。露出・画角などはシーンが置いた主カメラの値を引き継ぐ。
// 使い方:
//   Update      : handler の OnUpdate で毎フレーム呼ぶ（World が止まっている間も呼ばれる所）
//   OnPreRender : handler の OnPreRender で呼ぶ（シーンがこのフレームに置いたカメラを覚えて、上書きし直す）
//   Shutdown    : アプリの終了の前に呼ぶ（入力の登録を外す）
// 上書き中は、物理の形などの距離の間引きの中心をフリーカメラの位置に置く。Camera の可視化が有効なら、
// シーンが置いた元のカメラの位置と錐台を重ね描きで出す。開発ビルドだけ。
// ---------------------------------------------------------------------------

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Input/FreeFlyCameraController.h"
#include "Core/Public/Input/IInputController.h"
#include "Core/Public/Input/InputRouter.h"
#include "Core/Public/Rendering/SceneProxy.h"
#include "Input/CameraInputCollector.h"
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace Game::Debug
{
    class DebugCameraOverride
    {
    public:
        /// 入力の受け手の順位。ゲーム（PriorityGame。入力の対応表と FreeCameraRig の集約役）より上、製品の UI より下
        static constexpr int32_t kInputPriority = NorvesLib::Core::Input::InputRouter::PriorityGame + 100;
        /// 上書きしたカメラの SourceCameraId（"DBGCAM01"）。TAA が切り替えとみなして履歴を捨てる
        static constexpr uint64_t kSourceCameraId = 0x444247434D413031ull;

        DebugCameraOverride();
        /// Shutdown を呼ぶ
        ~DebugCameraOverride();

        DebugCameraOverride(const DebugCameraOverride&) = delete;
        DebugCameraOverride& operator=(const DebugCameraOverride&) = delete;
        DebugCameraOverride(DebugCameraOverride&&) = delete;
        DebugCameraOverride& operator=(DebugCameraOverride&&) = delete;

        /// 有効・無効を切り替える。有効にするとき、今の主カメラの位置と向きからコントローラーを置き、入力の受け手を登録する。
        /// 無効にするとき、入力の登録を外し、シーンが置いた主カメラへ戻す
        void SetEnabled(bool bEnabled);
        void Toggle() { SetEnabled(!m_bEnabled); }
        bool IsEnabled() const { return m_bEnabled; }

        /// 有効なら、そのフレームの入力でコントローラーを進め、主カメラを上書きする（handler の OnUpdate で毎フレーム呼ぶ。
        /// OnLateUpdate は World が止まっている間は呼ばれないので使わない。deltaTime は実時間のフレームの秒）
        void Update(float deltaTime);
        /// 有効で、シーンがこのフレームに主カメラを置き直していれば、それを覚えてから主カメラをもう一度上書きする
        /// （置き直していなければ書かない。シーンが後から置き直しても上書きを保つ）
        void OnPreRender();

        /// 上書きする前のカメラ（シーンが置いた主カメラ）の最後の値
        const NorvesLib::Core::Rendering::CameraProxy& GetSceneCamera() const { return m_SceneCamera; }

        /// 入力の登録を外して無効にする（アプリの終了・シーンの破棄の前に呼んでよい。何度呼んでもよい）
        void Shutdown();

    private:
        /// 移動・視点の入力を消費する。マウスの移動量はカーソル固定中は生の移動、固定していない間は通常の移動から集約する
        class InputReceiver final : public NorvesLib::Core::Input::IInputController
        {
        public:
            explicit InputReceiver(Game::Input::CameraInputCollector& collector)
                : m_Collector(collector)
            {
            }

            bool OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event) override;
            bool OnMouseMove(const NorvesLib::Core::Input::MouseMoveEvent& event) override;
            bool OnMouseRawMove(const NorvesLib::Core::Input::MouseRawMoveEvent& event) override;
            bool OnMouseScroll(const NorvesLib::Core::Input::MouseScrollEvent& event) override;
            bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
            bool OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event) override;
            bool OnGamepadSample(const NorvesLib::Core::Input::GamepadSampleEvent& event) override;
            void OnInputReset() override;
            const char* DebugName() const override { return "DebugCameraOverride"; }

        private:
            Game::Input::CameraInputCollector& m_Collector;
        };

        /// 今の主カメラが上書きでなければ、シーンが置いたカメラとして覚えて true
        bool RememberSceneCamera(NorvesLib::Core::Engine::Engine& engine);
        /// シーンのカメラにコントローラーの姿勢を当てて主カメラへ書き、間引きの中心をフリーカメラの位置に置く
        void WriteOverride(NorvesLib::Core::Engine::Engine& engine);
        /// Camera の可視化が有効なら、シーンが置いた元のカメラの位置・向き・錐台を重ね描きで描く
        void DrawSceneCamera() const;
        /// 入力の登録を外す（登録していなければ何もしない）
        void UnregisterInput();

        NorvesLib::Core::Input::FreeFlyCameraController m_Controller;
        Game::Input::CameraInputCollector m_Collector;
        InputReceiver m_Receiver;
        NorvesLib::Core::Rendering::CameraProxy m_SceneCamera;
        NorvesLib::Core::Engine::Engine* m_RegisteredEngine = nullptr;
        bool m_bEnabled = false;
    };
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT
