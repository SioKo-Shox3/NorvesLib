#include "Debug/DebugLabelQueue.h"
#include "Debug/DebugConfig.h"

// デバッグ文字の登録と投影を Release に入れない。撮影時の抑止は全構成で受け取る。
#if NORVES_BUILD_DEVELOPMENT
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "Rendering/CameraViewConstants.h"
#include <cmath>
#endif

namespace NorvesLib::Debug
{
#if NORVES_BUILD_DEVELOPMENT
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
#endif

    void DebugLabelQueue::SetAccepting(bool bAccepting)
    {
#if NORVES_BUILD_DEVELOPMENT
        m_bAccepting = bAccepting;
        if (!bAccepting)
        {
            Clear();
        }
#else
        (void)bAccepting;
#endif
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
#if NORVES_BUILD_DEVELOPMENT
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
#else
        (void)position;
        (void)text;
        (void)color;
        return false;
#endif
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

    bool ProjectWorldToScreen(const Core::Rendering::CameraProxy& camera, const Math::Vector3& worldPosition,
                              const Core::Rendering::ViewportRect& screenViewport, Math::Vector2& outScreen)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!IsFinite(worldPosition) || !std::isfinite(screenViewport.X) || !std::isfinite(screenViewport.Y) ||
            !std::isfinite(screenViewport.Width) || !std::isfinite(screenViewport.Height) ||
            !(screenViewport.Width > 0.0f && screenViewport.Height > 0.0f))
        {
            return false;
        }

        const Math::Vector3 position(camera.PositionX, camera.PositionY, camera.PositionZ);
        const Math::Vector3 forward(camera.ForwardX, camera.ForwardY, camera.ForwardZ);
        const Math::Vector3 up(camera.UpX, camera.UpY, camera.UpZ);
        if (!IsFinite(position) || !IsFinite(forward) || !IsFinite(up) ||
            forward.LengthSquared() <= Math::Constants::EPSILON ||
            Math::Vector3::Cross(forward.Normalized(), up).LengthSquared() <= Math::Constants::EPSILON)
        {
            return false;
        }

        using Core::Rendering::CameraViewConstants;
        const Math::Vector4 view = Math::MatrixUtils::TransformPoint(
            CameraViewConstants::BuildViewMatrix(camera), worldPosition);
        // ビュー空間では前方が -Z。射影前の距離で近い面を判定すると深度の向きに依存しない。
        const float depth = -view.z;
        if (!(depth >= 0.0f && depth >= camera.NearPlane))
        {
            return false;
        }

        if (camera.Projection == Core::Rendering::ProjectionType::Orthographic &&
            !(camera.OrthoWidth > 0.0f && camera.OrthoHeight > 0.0f))
        {
            return false;
        }

        Core::Rendering::CameraProxy unjitteredCamera = camera;
        unjitteredCamera.ProjectionJitterNdcX = 0.0f;
        unjitteredCamera.ProjectionJitterNdcY = 0.0f;
        // 射影行列の前方は +Z。Y の反転は画面座標へ写すときに行う。
        const Math::Vector4 clip = CameraViewConstants::BuildProjectionMatrix(unjitteredCamera, camera.AspectRatio) *
                                   Math::Vector4(view.x, view.y, depth, view.w);
        if (!IsFinite(clip) || !(clip.w > 0.0f) || std::fabs(clip.x) > clip.w || std::fabs(clip.y) > clip.w)
        {
            return false;
        }

        const float ndcX = clip.x / clip.w;
        const float ndcY = clip.y / clip.w;
        const Math::Vector2 screen(screenViewport.X + (ndcX * 0.5f + 0.5f) * screenViewport.Width,
                                   screenViewport.Y + (0.5f - ndcY * 0.5f) * screenViewport.Height);
        if (!std::isfinite(screen.x) || !std::isfinite(screen.y))
        {
            return false;
        }
        outScreen = screen;
        return true;
#else
        (void)camera;
        (void)worldPosition;
        (void)screenViewport;
        (void)outScreen;
        return false;
#endif
    }
} // namespace NorvesLib::Debug
