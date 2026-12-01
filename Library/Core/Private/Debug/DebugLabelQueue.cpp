#include "Debug/DebugLabelQueue.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"
#include "Rendering/PathTracingCamera.h"
#include "Rendering/SceneProxy.h"
#include <cmath>

namespace NorvesLib::Debug
{
    namespace
    {
        bool IsFinite(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool IsFinite(const Math::Vector4& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
        }

        /// text を dest（終端を含め capacity バイト）へ写す。入りきらないときは UTF-8 の文字の途中で切らない
        void CopyUtf8Truncated(char* dest, uint32_t capacity, const char* text)
        {
            uint32_t length = 0;
            while (text[length] != '\0' && length + 1u < capacity)
            {
                ++length;
            }
            if (text[length] != '\0')
            {
                // 切り詰めた: 切る位置が文字の途中（継続バイト 10xxxxxx）なら、その文字の先頭まで戻す
                while (length > 0u && (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u)
                {
                    --length;
                }
            }
            for (uint32_t index = 0; index < length; ++index)
            {
                dest[index] = text[index];
            }
            dest[length] = '\0';
        }
    } // namespace

    void DebugLabelQueue::SetAccepting(bool bAccepting)
    {
        m_bAccepting = bAccepting;
        if (!bAccepting)
        {
            Clear();
        }
    }

    void DebugLabelQueue::SetSuppressed(bool bSuppressed)
    {
        m_bSuppressed = bSuppressed;
        if (bSuppressed)
        {
            Clear();
        }
    }

    bool DebugLabelQueue::IsAccepting() const
    {
        return m_bAccepting && !m_bSuppressed;
    }

    bool DebugLabelQueue::AddLabel(const Math::Vector3& position, const char* text, const Math::Vector4& color)
    {
        if (!IsAccepting() || text == nullptr || text[0] == '\0' || !IsFinite(position) || !IsFinite(color))
        {
            return false;
        }
        if (m_Labels.size() >= kMaxLabels)
        {
            if (!m_bCapacityWarned)
            {
                NORVES_LOG_WARNING("DebugDraw",
                                   "デバッグの文字の上限を超えたので、このフレームの残りの文字を捨てる。上限=%u",
                                   kMaxLabels);
                m_bCapacityWarned = true;
            }
            return false;
        }

        DebugLabel& label = m_Labels.emplace_back();
        label.Position = position;
        label.Color = color;
        CopyUtf8Truncated(label.Text, DebugLabel::kMaxTextBytes, text);
        return true;
    }

    const Core::Container::VariableArray<DebugLabel>& DebugLabelQueue::GetLabels() const
    {
        return m_Labels;
    }

    size_t DebugLabelQueue::GetLabelCount() const
    {
        return m_Labels.size();
    }

    void DebugLabelQueue::Clear()
    {
        m_Labels.clear();
        m_bCapacityWarned = false;
    }

    bool ProjectWorldToScreen(const Core::Rendering::CameraProxy& sourceCamera, const Math::Vector3& worldPosition,
                              float screenWidth, float screenHeight, float renderScale, Math::Vector2& outScreen)
    {
        if (!(screenWidth > 0.0f) || !(screenHeight > 0.0f) || !(renderScale > 0.0f) || !std::isfinite(renderScale) ||
            !IsFinite(worldPosition))
        {
            return false;
        }

        // 物理レンズの垂直画角を、RenderingCoordinator が主カメラをパケットへ書くときと同じく画面の縦横比で確定する
        // （描画の解像度は画面 × renderScale なので縦横比は画面と同じ）
        Core::Rendering::CameraProxy camera = sourceCamera;
        Core::Rendering::ResolveCameraLens(camera, screenWidth / screenHeight);

        // ビューポート（描画の画素）を画面の画素へ移す。幅か高さが 0 以下なら、描画と同じく画面の全体
        float viewportX = 0.0f;
        float viewportY = 0.0f;
        float viewportWidth = screenWidth;
        float viewportHeight = screenHeight;
        const Core::Rendering::ViewportRect& viewport = camera.Viewport;
        if (viewport.Width > 0.0f && viewport.Height > 0.0f && std::isfinite(viewport.X) &&
            std::isfinite(viewport.Y) && std::isfinite(viewport.Width) && std::isfinite(viewport.Height))
        {
            viewportX = viewport.X / renderScale;
            viewportY = viewport.Y / renderScale;
            viewportWidth = viewport.Width / renderScale;
            viewportHeight = viewport.Height / renderScale;
        }

        const Math::Vector3 position(camera.PositionX, camera.PositionY, camera.PositionZ);
        const Math::Vector3 forwardRaw(camera.ForwardX, camera.ForwardY, camera.ForwardZ);
        const Math::Vector3 upRaw(camera.UpX, camera.UpY, camera.UpZ);
        if (!IsFinite(position) || !IsFinite(forwardRaw) || !IsFinite(upRaw))
        {
            return false;
        }
        if (forwardRaw.LengthSquared() <= Math::Constants::EPSILON)
        {
            return false;
        }

        // 右手系・Y 上で +Z を向くと画面の右は -X。cross(forward, up) がそれになる
        const Math::Vector3 forward = forwardRaw.Normalized();
        const Math::Vector3 rightRaw = Math::Vector3::Cross(forward, upRaw);
        if (rightRaw.LengthSquared() <= Math::Constants::EPSILON)
        {
            return false;
        }
        const Math::Vector3 right = rightRaw.Normalized();
        const Math::Vector3 trueUp = Math::Vector3::Cross(right, forward);

        const Math::Vector3 delta = worldPosition - position;
        const float x = Math::Vector3::Dot(delta, right);
        const float y = Math::Vector3::Dot(delta, trueUp);
        const float z = Math::Vector3::Dot(delta, forward);

        float ndcX = 0.0f;
        float ndcY = 0.0f;
        if (camera.Projection == Core::Rendering::ProjectionType::Perspective)
        {
            if (z <= camera.NearPlane)
            {
                return false;
            }
            const float halfFovRadians = camera.FieldOfView * (Math::Constants::PI / 180.0f) * 0.5f;
            const float tanHalfFov = std::tan(halfFovRadians);
            const float aspect = viewportWidth / viewportHeight;
            if (!std::isfinite(tanHalfFov) || !(tanHalfFov > 0.0f))
            {
                return false;
            }
            ndcX = x / (z * tanHalfFov * aspect);
            ndcY = y / (z * tanHalfFov);
        }
        else
        {
            if (z < 0.0f || !(camera.OrthoWidth > 0.0f) || !(camera.OrthoHeight > 0.0f))
            {
                return false;
            }
            ndcX = x / (camera.OrthoWidth * 0.5f);
            ndcY = y / (camera.OrthoHeight * 0.5f);
        }

        if (!std::isfinite(ndcX) || !std::isfinite(ndcY) || std::fabs(ndcX) > 1.0f || std::fabs(ndcY) > 1.0f)
        {
            return false;
        }

        // 拾い上げの光線（CameraPicking の BuildPickRay）の逆: ビューポートの中の位置へ写す
        outScreen = Math::Vector2(viewportX + (ndcX * 0.5f + 0.5f) * viewportWidth,
                                  viewportY + (0.5f - ndcY * 0.5f) * viewportHeight);
        return true;
    }
} // namespace NorvesLib::Debug
