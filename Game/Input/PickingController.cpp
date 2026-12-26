#include "Input/PickingController.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Scene/SceneQuery.h"
#include "Core/Public/Rendering/CameraPicking.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "Core/Public/Rendering/SceneProxy.h"
#include "Core/Public/Math/GeometryTypes.h"
#include "Core/Public/Math/Vector4.h"

namespace
{
    constexpr float ClickThresholdPixels = 4.0f;
    constexpr float RayLength = 1000.0f;
    const NorvesLib::Math::Vector4 SelectionColor(0.1f, 0.85f, 1.0f, 1.0f);
    const NorvesLib::Math::Vector4 SelectionSphereColor(0.1f, 0.85f, 1.0f, 1.0f);
    const NorvesLib::Math::Vector4 RayColor(1.0f, 0.25f, 0.1f, 0.75f);

    bool ConvertToRenderPixels(const NorvesLib::Core::Rendering::RenderingCoordinator& coordinator, float& x, float& y)
    {
        const auto& screen = coordinator.GetScreen();
        const uint32_t screenWidth = screen.GetWidth();
        const uint32_t screenHeight = screen.GetHeight();
        NorvesLib::Core::Rendering::CameraProxy resolvedCamera;
        NorvesLib::Core::Rendering::ViewportRect pixelRect;
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        if (screenWidth == 0 || screenHeight == 0 ||
            !coordinator.ResolvePrimarySceneViewport(nullptr, resolvedCamera, pixelRect, renderWidth, renderHeight) ||
            renderWidth == 0 || renderHeight == 0)
        {
            return false;
        }

        const float scaleX = static_cast<float>(renderWidth) / static_cast<float>(screenWidth);
        const float scaleY = static_cast<float>(renderHeight) / static_cast<float>(screenHeight);
        x *= scaleX;
        y *= scaleY;
        return true;
    }
} // namespace

namespace Game::Input
{

    void PickingController::OnInputReset()
    {
        // 進行中のsphereだけがpreview。確定済みのsphere表示は維持する。
        if(m_bSphereSelecting) m_bHasSelectionSphere = false;
        m_bLeftPressed = false;
        m_bBoxSelecting = false;
        m_bSphereSelecting = false;
        m_PressX = m_PressY = 0.0f;
        m_BoxStartX = m_BoxStartY = 0.0f;
        m_SphereCenterX = m_SphereCenterY = 0.0f;
    }

    void PickingController::SetFallbackSelectionDepth(float depth)
    {
        m_FallbackSelectionDepth = depth;
    }

    bool PickingController::OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event)
    {
        if (event.Button != NorvesLib::Core::Input::MouseButton::Left)
        {
            return false;
        }

        if (event.Action == NorvesLib::Core::Input::InputAction::Pressed)
        {
            NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
            const bool bCtrl =
                (engine != nullptr) && engine->GetInputSystem().GetState().IsCtrlDown();
            const bool bShift =
                (engine != nullptr) && engine->GetInputSystem().GetState().IsShiftDown();

            if (bCtrl)
            {
                m_bSphereSelecting = true;
                m_SphereCenterX = event.PositionX;
                m_SphereCenterY = event.PositionY;
                m_bBoxSelecting = false;
                m_bLeftPressed = false;
                m_bHasSelectionSphere = false;
                return true;
            }

            if (bShift)
            {
                m_bSphereSelecting = false;
                m_bBoxSelecting = true;
                m_BoxStartX = event.PositionX;
                m_BoxStartY = event.PositionY;
                m_bLeftPressed = false;
                return true;
            }

            m_bSphereSelecting = false;
            m_bBoxSelecting = false;
            m_bLeftPressed = true;
            m_PressX = event.PositionX;
            m_PressY = event.PositionY;
            return false;
        }

        if (event.Action == NorvesLib::Core::Input::InputAction::Released)
        {
            if (m_bSphereSelecting)
            {
                m_bSphereSelecting = false;
                PerformSphereSelect(m_SphereCenterX, m_SphereCenterY, event.PositionX, event.PositionY);
                return true;
            }

            if (m_bBoxSelecting)
            {
                m_bBoxSelecting = false;
                PerformBoxSelect(m_BoxStartX, m_BoxStartY, event.PositionX, event.PositionY);
                return true;
            }

            if (m_bLeftPressed)
            {
                m_bLeftPressed = false;

                const float dx = event.PositionX - m_PressX;
                const float dy = event.PositionY - m_PressY;
                if (dx * dx + dy * dy <= ClickThresholdPixels * ClickThresholdPixels)
                {
                    PerformPick(event.PositionX, event.PositionY);
                }
            }
        }

        return false;
    }

    bool PickingController::OnMouseMove(const NorvesLib::Core::Input::MouseMoveEvent& event)
    {
        if (m_bSphereSelecting)
        {
            NorvesLib::Math::Sphere sphere;
            if (BuildSelectionSphereFromScreen(
                    m_SphereCenterX,
                    m_SphereCenterY,
                    event.PositionX,
                    event.PositionY,
                    sphere))
            {
                m_SelectionSphere = sphere;
                m_bHasSelectionSphere = true;
            }
            else
            {
                m_bHasSelectionSphere = false;
            }
        }

        return false;
    }

    void PickingController::DrawSelection()
    {
        if (m_bHasSelectionSphere)
        {
            NorvesLib::Core::GEngine.GetDebugDraw().AddSphere(m_SelectionSphere, SelectionSphereColor);
        }

        if (m_SelectionHandles.empty())
        {
            return;
        }

        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            m_SelectionHandles.clear();
            return;
        }

        // 選択は照会の対象の World の Entity。破棄済み・別の World のハンドルは解決されず選択から外れる
        NorvesLib::Core::World& world = engine->GetWorld();
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::EntityHandle> liveHandles;
        liveHandles.reserve(m_SelectionHandles.size());

        for (const NorvesLib::Core::EntityHandle& handle : m_SelectionHandles)
        {
            if (!handle.IsValid())
            {
                continue;
            }

            NorvesLib::Core::Entity* entity = world.ResolveEntityHandle(handle);
            if (entity == nullptr)
            {
                continue;
            }

            liveHandles.push_back(handle);

            NorvesLib::Math::AABB bounds;
            if (entity->GetWorldAABB(bounds))
            {
                NorvesLib::Core::GEngine.GetDebugDraw().AddAABB(bounds, SelectionColor);
            }
        }

        m_SelectionHandles = liveHandles;
    }

    void PickingController::ClearSelection()
    {
        m_SelectionHandles.clear();
        m_bSphereSelecting = false;
        m_bHasSelectionSphere = false;
    }

    void PickingController::PerformPick(float screenX, float screenY)
    {
        m_bSphereSelecting = false;
        m_bHasSelectionSphere = false;
        m_SelectionHandles.clear();

        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return;
        }

        const auto& coordinator = engine->GetRenderWorld().GetRenderingCoordinator();
        const auto& camera = coordinator.GetMainCamera();
        if (!camera.IsValid() ||
            !ConvertToRenderPixels(coordinator, screenX, screenY))
        {
            return;
        }

        NorvesLib::Math::Ray ray;
        if (!NorvesLib::Core::Rendering::BuildPickingRay(camera, screenX, screenY, ray))
        {
            return;
        }

        NorvesLib::Core::GEngine.GetDebugDraw().AddLine(
            ray.Origin,
            ray.Origin + ray.Direction * RayLength,
            RayColor);

        NorvesLib::Core::Scene::RaycastHit hit;
        const bool bHit = engine->GetSceneQuery().Raycast(ray, hit);
        if (bHit && hit.HitEntity != nullptr)
        {
            NorvesLib::Core::EntityHandle handle = hit.HitEntity->GetEntityHandle();
            if (handle.IsValid())
            {
                m_SelectionHandles.push_back(handle);
            }
        }
    }

    void PickingController::PerformBoxSelect(float x0, float y0, float x1, float y1)
    {
        m_bSphereSelecting = false;
        m_bHasSelectionSphere = false;

        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            m_SelectionHandles.clear();
            return;
        }

        const auto& coordinator = engine->GetRenderWorld().GetRenderingCoordinator();
        const auto& camera = coordinator.GetMainCamera();
        if (!camera.IsValid() ||
            !ConvertToRenderPixels(coordinator, x0, y0) ||
            !ConvertToRenderPixels(coordinator, x1, y1))
        {
            m_SelectionHandles.clear();
            return;
        }

        NorvesLib::Math::Frustum frustum;
        if (!NorvesLib::Core::Rendering::BuildScreenRectFrustum(camera, x0, y0, x1, y1, frustum))
        {
            m_SelectionHandles.clear();
            return;
        }

        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Entity*> hits;
        engine->GetSceneQuery().QueryFrustum(frustum, hits);

        m_SelectionHandles.clear();
        for (NorvesLib::Core::Entity* entity : hits)
        {
            if (entity == nullptr)
            {
                continue;
            }

            NorvesLib::Core::EntityHandle handle = entity->GetEntityHandle();
            if (handle.IsValid())
            {
                m_SelectionHandles.push_back(handle);
            }
        }
    }

    void PickingController::PerformSphereSelect(float centerX, float centerY, float edgeX, float edgeY)
    {
        m_bSphereSelecting = false;

        NorvesLib::Math::Sphere sphere;
        if (!BuildSelectionSphereFromScreen(centerX, centerY, edgeX, edgeY, sphere))
        {
            m_SelectionHandles.clear();
            m_bHasSelectionSphere = false;
            return;
        }

        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            m_SelectionHandles.clear();
            m_bHasSelectionSphere = false;
            return;
        }

        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Entity*> hits;
        // OverlapSphere は Entity 中心ではなく、Entity AABB と球の交差で選択する。
        engine->GetSceneQuery().OverlapSphere(sphere, hits);

        m_SelectionHandles.clear();
        for (NorvesLib::Core::Entity* entity : hits)
        {
            if (entity == nullptr)
            {
                continue;
            }

            NorvesLib::Core::EntityHandle handle = entity->GetEntityHandle();
            if (handle.IsValid())
            {
                m_SelectionHandles.push_back(handle);
            }
        }

        m_SelectionSphere = sphere;
        m_bHasSelectionSphere = true;
    }

    bool PickingController::BuildSelectionSphereFromScreen(
        float centerX,
        float centerY,
        float edgeX,
        float edgeY,
        NorvesLib::Math::Sphere& outSphere) const
    {
        NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return false;
        }

        const auto& coordinator = engine->GetRenderWorld().GetRenderingCoordinator();
        const auto& camera = coordinator.GetMainCamera();
        if (!camera.IsValid() ||
            !ConvertToRenderPixels(coordinator, centerX, centerY) ||
            !ConvertToRenderPixels(coordinator, edgeX, edgeY))
        {
            return false;
        }

        NorvesLib::Math::Ray centerRay;
        if (!NorvesLib::Core::Rendering::BuildPickingRay(camera, centerX, centerY, centerRay))
        {
            return false;
        }

        NorvesLib::Core::Scene::RaycastHit hit;
        const bool bHit = engine->GetSceneQuery().Raycast(centerRay, hit);

        // 入力 dispatch は BeginFrame 後・Tick 前に走るため、click/box と同じ
        // 前フレームの SceneQuery キャッシュを見る。HitEntity は深度決定に使わず保持しない。
        const float depth = bHit ? hit.Distance : m_FallbackSelectionDepth;
        // カメラが AABB 内部にある場合は hit.Distance が 0 になりうる。
        return NorvesLib::Core::Rendering::BuildSelectionSphere(
            camera,
            centerX,
            centerY,
            edgeX,
            edgeY,
            depth,
            outSphere);
    }

} // namespace Game::Input
