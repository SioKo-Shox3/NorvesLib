#include "Debug/DebugCameraOverride.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Application/IWindow.h"
#include "Core/Public/Debug/DebugVisFlags.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Math/MathTypes.h"
#include "Core/Public/Math/Vector3.h"
#include "Core/Public/Math/Vector4.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "Debug/DebugToolActions.h"
#include "Debug/DebugToolInput.h"
#include "Input/GameInputActions.h"

#include <algorithm>
#include <cmath>

namespace Game::Debug
{
    namespace
    {
        using NorvesLib::Core::Input::InputAction;
        using NorvesLib::Core::Input::KeyCode;
        using NorvesLib::Math::Vector3;
        using NorvesLib::Math::Vector4;

        constexpr float kRadiansToDegrees = 180.0f / NorvesLib::Math::Constants::PI;
        constexpr float kDegreesToRadians = NorvesLib::Math::Constants::PI / 180.0f;

        bool IsCursorLocked()
        {
            const auto* engine = NorvesLib::Core::Engine::GEngine;
            const auto* window = engine != nullptr ? engine->GetMainWindow() : nullptr;
            return window != nullptr && window->GetCursorMode() == NorvesLib::ECursorMode::Locked;
        }

        /// 押下と連打だけを消費する（離したイベントは下の受け手へも通し、シーン側のキーが押されたまま残らないようにする）
        bool IsPressOrRepeat(InputAction action)
        {
            return action == InputAction::Pressed || action == InputAction::Repeat;
        }

        /// 自由飛行が読むキー（CameraInputCollector の kTrackedKeys と同じ WASD・QE・Shift）
        bool IsCameraMoveKey(KeyCode code)
        {
            switch (code)
            {
            case KeyCode::W:
            case KeyCode::A:
            case KeyCode::S:
            case KeyCode::D:
            case KeyCode::Q:
            case KeyCode::E:
            case KeyCode::LeftShift:
            case KeyCode::RightShift:
                return true;
            default:
                return false;
            }
        }

        Vector3 GetCameraPosition(const NorvesLib::Core::Rendering::CameraProxy& camera)
        {
            return Vector3(camera.PositionX, camera.PositionY, camera.PositionZ);
        }
    } // namespace

    // ---------------------------------------------------------------------------
    // 入力の受け手
    // ---------------------------------------------------------------------------

    bool DebugCameraOverride::InputReceiver::OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event)
    {
        (void)m_Collector.OnMouseButton(event);
        // 視点の回転に使う右ボタンの押下だけを消費する
        return event.Button == NorvesLib::Core::Input::MouseButton::Right && event.Action == InputAction::Pressed;
    }

    bool DebugCameraOverride::InputReceiver::OnMouseMove(const NorvesLib::Core::Input::MouseMoveEvent& event)
    {
        // 固定中の移動量は生のイベントから集約する
        if (!IsCursorLocked())
        {
            (void)m_Collector.OnMouseMove(event);
        }
        return true;
    }

    bool DebugCameraOverride::InputReceiver::OnMouseRawMove(const NorvesLib::Core::Input::MouseRawMoveEvent& event)
    {
        if (IsCursorLocked())
        {
            (void)m_Collector.AddMouseDelta(event.DeltaX, event.DeltaY);
        }
        // カーソルの状態にかかわらず消費し、下の受け手へ流さない
        return true;
    }

    bool DebugCameraOverride::InputReceiver::OnMouseScroll(const NorvesLib::Core::Input::MouseScrollEvent& event)
    {
        (void)m_Collector.OnMouseScroll(event);
        return true;
    }

    bool DebugCameraOverride::InputReceiver::OnKey(const NorvesLib::Core::Input::KeyEvent& event)
    {
        (void)m_Collector.OnKey(event);
        // 移動のキーだけを消費する。デバッグの切り替えなどに使うキーはほかの受け手にも届ける
        return IsCameraMoveKey(event.Code) && IsPressOrRepeat(event.Action);
    }

    bool DebugCameraOverride::InputReceiver::OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event)
    {
        (void)m_Collector.OnGamepadButton(event);
        return false;
    }

    bool DebugCameraOverride::InputReceiver::OnGamepadSample(const NorvesLib::Core::Input::GamepadSampleEvent& event)
    {
        // スティックとトリガーのイベントは下の受け手へ流さない。保持された軸は専用の入力文脈でシーン側の評価を止める
        (void)m_Collector.OnGamepadSample(event);
        return true;
    }

    void DebugCameraOverride::InputReceiver::OnInputReset()
    {
        m_Collector.ResetAll();
    }

    // ---------------------------------------------------------------------------
    // DebugCameraOverride
    // ---------------------------------------------------------------------------

    DebugCameraOverride::DebugCameraOverride()
        : m_Receiver(m_Collector)
    {
    }

    DebugCameraOverride::~DebugCameraOverride()
    {
        Shutdown();
    }

    void DebugCameraOverride::SetEnabled(bool bEnabled)
    {
        if (bEnabled == m_bEnabled)
        {
            return;
        }

        if (bEnabled)
        {
            NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
            if (engine == nullptr)
            {
                LOG_WARNING("エンジンが無いので、デバッグのフリーカメラを有効にできない");
                return;
            }

            // 今の主カメラの位置と向きからフリーカメラを始める
            // （前方向 = (−sinYaw·cosPitch, sinPitch, cosYaw·cosPitch) が FreeFlyCameraController の約束）
            m_SceneCamera = engine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
            const Vector3 forwardRaw(m_SceneCamera.ForwardX, m_SceneCamera.ForwardY, m_SceneCamera.ForwardZ);
            float yawDegrees = 0.0f;
            float pitchDegrees = 0.0f;
            if (forwardRaw.LengthSquared() > NorvesLib::Math::Constants::EPSILON)
            {
                const Vector3 forward = forwardRaw.Normalized();
                pitchDegrees = std::asin(std::clamp(forward.y, -1.0f, 1.0f)) * kRadiansToDegrees;
                yawDegrees = std::atan2(-forward.x, forward.z) * kRadiansToDegrees;
            }
            m_Controller.Initialize(GetCameraPosition(m_SceneCamera), yawDegrees, pitchDegrees);

            m_Collector.ResetAll();
            // 切り替える前から押していた移動のキー・倒していたスティックを、下の受け手（シーンの自由飛行のカメラ・
            // 入力の対応表）で離した扱いにする。上書きの間は押下を消費するので、そのままだと離すまで押したままになる
            {
                const DebugToolInput::ScopedPreserveStateOnReset preserveToolInput(m_PreservedToolInput);
                engine->GetInputRouter().NotifyInputReset();
            }
            engine->GetInputRouter().RegisterController(&m_Receiver, kInputPriority);
            m_RegisteredEngine = engine;
            m_bContextPushed = engine->GetInputMapper().PushContext(DebugToolActions::DebugCameraContext);
            if (!m_bContextPushed)
            {
                LOG_WARNING("フリーカメラの入力文脈を積めなかったため、シーン側の入力アクションは止めずに続ける");
            }
            m_bEnabled = true;
            WriteOverride(*engine);
            LOG_INFO("デバッグのフリーカメラを有効にした");
            return;
        }

        Disable();
        LOG_INFO("デバッグのフリーカメラを無効にした");
    }

    void DebugCameraOverride::Disable()
    {
        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        UnregisterInput();
        m_Collector.ResetAll();
        m_bEnabled = false;
        NorvesLib::Core::GEngine.GetDebugDraw().ClearCullOrigin();
        NorvesLib::Core::GEngine.GetDebugDraw().ClearViewPoseOverride();
        if (engine != nullptr)
        {
            // シーンが置いた主カメラへ戻す（毎フレーム置き直さないシーンでも、上書きの姿勢が残らないようにする）
            engine->GetRenderWorld().SetMainCamera(m_SceneCamera);
        }
    }

    void DebugCameraOverride::Update(float deltaTime)
    {
        if (!m_bEnabled)
        {
            return;
        }
        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return;
        }

        if (m_bContextPushed)
        {
            const auto activeContext = engine->GetInputMapper().GetActiveContext();
            if (activeContext != DebugToolActions::DebugCameraContext && activeContext != InputActions::MenuContext)
            {
                LOG_INFO("入力文脈が切り替わったため、デバッグのフリーカメラを無効にした");
                Disable();
                return;
            }
        }

        RememberSceneCamera(*engine);
        const float frameSeconds = (std::isfinite(deltaTime) && deltaTime > 0.0f) ? deltaTime : 0.0f;
        const NorvesLib::Core::Input::InputState input = m_Collector.BuildFrameInputState();
        m_Controller.Update(input, frameSeconds);
        m_Collector.ResetFrame();
        WriteOverride(*engine);
        DrawSceneCamera();
    }

    void DebugCameraOverride::OnPreRender()
    {
        if (!m_bEnabled)
        {
            return;
        }
        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return;
        }
        // OnUpdate の後に GameMode・World の更新でシーンが主カメラを置き直していれば、ここで覚えてから上書きし直す
        // （置き直していなければ主カメラは上書きのままなので、書かない）
        if (RememberSceneCamera(*engine))
        {
            WriteOverride(*engine);
        }
    }

    void DebugCameraOverride::Shutdown()
    {
        m_PreservedToolInput = nullptr;
        UnregisterInput();
        m_Collector.ResetAll();
        if (m_bEnabled)
        {
            m_bEnabled = false;
            NorvesLib::Core::GEngine.GetDebugDraw().ClearCullOrigin();
            NorvesLib::Core::GEngine.GetDebugDraw().ClearViewPoseOverride();
        }
    }

    void DebugCameraOverride::UnregisterInput()
    {
        if (m_RegisteredEngine == nullptr)
        {
            return;
        }
        // 登録したときのエンジンが今も生きているときだけ外す（終了の後に呼ばれても壊れた参照を触らない）
        if (m_RegisteredEngine == NorvesLib::Core::Engine::GEngine)
        {
            if (m_bContextPushed)
            {
                (void)m_RegisteredEngine->GetInputMapper().RemoveContext(DebugToolActions::DebugCameraContext);
            }
            m_RegisteredEngine->GetInputRouter().UnregisterController(&m_Receiver);
        }
        m_bContextPushed = false;
        m_RegisteredEngine = nullptr;
    }

    bool DebugCameraOverride::RememberSceneCamera(NorvesLib::Core::Engine::Engine& engine)
    {
        const NorvesLib::Core::Rendering::CameraProxy& current =
            engine.GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
        if (current.SourceCameraId == kSourceCameraId)
        {
            return false;
        }
        m_SceneCamera = current;
        return true;
    }

    void DebugCameraOverride::WriteOverride(NorvesLib::Core::Engine::Engine& engine)
    {
        NorvesLib::Core::Rendering::CameraProxy proxy = m_SceneCamera;
        m_Controller.ApplyTo(proxy);
        proxy.SourceCameraId = kSourceCameraId;
        engine.GetRenderWorld().SetMainCamera(proxy);
        NorvesLib::Core::Rendering::DebugDrawQueue& debugDraw = NorvesLib::Core::GEngine.GetDebugDraw();
        // 物理の形などの距離の間引きは、フリーカメラの周りを描く
        debugDraw.SetCullOrigin(m_Controller.GetPosition());
        // 主カメラの上書き（OnPreRender）より先に描く文字の投影も、この姿勢にそろえる
        debugDraw.SetViewPoseOverride(Vector3(proxy.PositionX, proxy.PositionY, proxy.PositionZ),
                                      Vector3(proxy.ForwardX, proxy.ForwardY, proxy.ForwardZ),
                                      Vector3(proxy.UpX, proxy.UpY, proxy.UpZ),
                                      Vector3(proxy.RightX, proxy.RightY, proxy.RightZ));
    }

    void DebugCameraOverride::DrawSceneCamera() const
    {
        using NorvesLib::Core::Rendering::DebugDrawDepth;
        NorvesLib::Core::Rendering::DebugDrawQueue& debugDraw = NorvesLib::Core::GEngine.GetDebugDraw();
        if (!debugDraw.IsVisEnabled(NorvesLib::Debug::VisFlag::Camera))
        {
            return;
        }

        const Vector3 position = GetCameraPosition(m_SceneCamera);
        const Vector3 forwardRaw(m_SceneCamera.ForwardX, m_SceneCamera.ForwardY, m_SceneCamera.ForwardZ);
        const Vector3 upRaw(m_SceneCamera.UpX, m_SceneCamera.UpY, m_SceneCamera.UpZ);
        if (forwardRaw.LengthSquared() <= NorvesLib::Math::Constants::EPSILON)
        {
            return;
        }
        const Vector3 forward = forwardRaw.Normalized();
        const Vector3 rightRaw = Vector3::Cross(forward, upRaw);
        if (rightRaw.LengthSquared() <= NorvesLib::Math::Constants::EPSILON)
        {
            return;
        }
        const Vector3 right = rightRaw.Normalized();
        const Vector3 up = Vector3::Cross(right, forward);

        const Vector4 color(1.0f, 0.85f, 0.1f, 1.0f);
        debugDraw.AddSphere(position, 0.15f, color, DebugDrawDepth::Overlay);
        debugDraw.AddArrow(position, position + forward * 1.0f, color, 0.0f, DebugDrawDepth::Overlay);

        // 主ビューの描画と同じ縦横比で、錐台に使うレンズを確定する
        const auto& coordinator = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderingCoordinator();
        NorvesLib::Core::Rendering::CameraProxy resolved;
        NorvesLib::Core::Rendering::ViewportRect pixelRect;
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        if (!coordinator.ResolvePrimarySceneViewport(&m_SceneCamera, resolved, pixelRect, renderWidth, renderHeight))
        {
            resolved = m_SceneCamera;
            if (!(resolved.AspectRatio > 0.0f))
            {
                resolved.AspectRatio = 16.0f / 9.0f;
            }
        }

        // 近い面と、遠い面（FarPlane と 10 m の近い方）の 4 隅を結ぶ錐台
        const float nearDistance = std::max(resolved.NearPlane, 0.01f);
        float farDistance = std::min(resolved.FarPlane, 10.0f);
        if (!(farDistance > nearDistance))
        {
            farDistance = nearDistance + 1.0f;
        }
        const bool bPerspective = resolved.Projection == NorvesLib::Core::Rendering::ProjectionType::Perspective;
        const float tanHalfFov = std::tan(resolved.FieldOfView * kDegreesToRadians * 0.5f);
        if (bPerspective && !(std::isfinite(tanHalfFov) && tanHalfFov > 0.0f))
        {
            return;
        }

        Vector3 corners[2][4];
        const float distances[2] = {nearDistance, farDistance};
        for (int plane = 0; plane < 2; ++plane)
        {
            const float distance = distances[plane];
            const float halfWidth = bPerspective
                                        ? distance * tanHalfFov * resolved.AspectRatio
                                        : resolved.OrthoWidth * 0.5f;
            const float halfHeight = bPerspective ? distance * tanHalfFov : resolved.OrthoHeight * 0.5f;
            const Vector3 center = position + forward * distance;
            corners[plane][0] = center - right * halfWidth - up * halfHeight;
            corners[plane][1] = center + right * halfWidth - up * halfHeight;
            corners[plane][2] = center + right * halfWidth + up * halfHeight;
            corners[plane][3] = center - right * halfWidth + up * halfHeight;
        }
        for (int plane = 0; plane < 2; ++plane)
        {
            for (int corner = 0; corner < 4; ++corner)
            {
                debugDraw.AddLine(corners[plane][corner], corners[plane][(corner + 1) % 4], color, DebugDrawDepth::Overlay);
            }
        }
        for (int corner = 0; corner < 4; ++corner)
        {
            debugDraw.AddLine(corners[0][corner], corners[1][corner], color, DebugDrawDepth::Overlay);
        }
    }
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT
