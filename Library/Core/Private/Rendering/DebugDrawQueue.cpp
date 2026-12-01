#include "Rendering/DebugDrawQueue.h"
#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"
#include "Rendering/SceneProxy.h"
#include <cmath>

namespace NorvesLib::Core::Rendering
{

namespace
{

constexpr float kTwoPi = 2.0f * Math::Constants::PI;
/// これより短い軸・線は向きを決められないとみなす
constexpr float kMinDirectionLength = 1.0e-5f;

DebugLineVertex MakeVertex(const Math::Vector3& position, const Math::Vector4& color)
{
    return DebugLineVertex{
        {position.x, position.y, position.z},
        {color.x, color.y, color.z, color.w}};
}

bool IsFinite(const Math::Vector3& value)
{
    return std::isfinite(value.x)
        && std::isfinite(value.y)
        && std::isfinite(value.z);
}

bool IsFinite(const Math::Vector4& value)
{
    return std::isfinite(value.x)
        && std::isfinite(value.y)
        && std::isfinite(value.z)
        && std::isfinite(value.w);
}

bool IsPositiveFinite(float value)
{
    return std::isfinite(value) && value > 0.0f;
}

/// 単位の向き n に直交する正規直交の 2 軸を作る（n の成分の小さい軸との外積を使う）
void MakeOrthonormalBasis(const Math::Vector3& n, Math::Vector3& outU, Math::Vector3& outV)
{
    const float absX = std::fabs(n.x);
    const float absY = std::fabs(n.y);
    const float absZ = std::fabs(n.z);
    Math::Vector3 reference(0.0f, 0.0f, 1.0f);
    if (absX <= absY && absX <= absZ)
    {
        reference = Math::Vector3(1.0f, 0.0f, 0.0f);
    }
    else if (absY <= absZ)
    {
        reference = Math::Vector3(0.0f, 1.0f, 0.0f);
    }
    outU = Math::Vector3::Cross(n, reference).Normalized();
    outV = Math::Vector3::Cross(n, outU);
}

const char* GetDepthName(DebugDrawDepth depth)
{
    return depth == DebugDrawDepth::Overlay ? "Overlay" : "Tested";
}

} // namespace

// ---------------------------------------------------------------------------
// PersistentDebugDrawQueue
// ---------------------------------------------------------------------------

bool PersistentDebugDrawQueue::HasRoom(size_t count)
{
    if (count <= static_cast<size_t>(kMaxPersistentLines) && m_Lines.size() <= kMaxPersistentLines - count)
    {
        return true;
    }
    if (!m_bCapacityWarned)
    {
        NORVES_LOG_WARNING(
            "DebugDraw",
            "持続のデバッグの線の上限を超えたので、足そうとした線を捨てる。今=%zu 足す=%zu 上限=%u",
            m_Lines.size(),
            count,
            kMaxPersistentLines);
        m_bCapacityWarned = true;
    }
    return false;
}

bool PersistentDebugDrawQueue::AddLine(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color,
                                       float lifetimeSeconds, DebugDrawDepth depth)
{
    if (!IsPositiveFinite(lifetimeSeconds) || !IsFinite(p0) || !IsFinite(p1))
    {
        return false;
    }
    if (!HasRoom(1u))
    {
        return false;
    }
    Line& line = m_Lines.emplace_back();
    line.P0 = p0;
    line.P1 = p1;
    line.Color = color;
    line.RemainingSeconds = lifetimeSeconds;
    line.Depth = depth;
    return true;
}

bool PersistentDebugDrawQueue::AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color,
                                           float lifetimeSeconds, bool bClosed, DebugDrawDepth depth)
{
    if (points == nullptr || pointCount < 2u || !IsPositiveFinite(lifetimeSeconds))
    {
        return false;
    }
    for (size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
    {
        if (!IsFinite(points[pointIndex]))
        {
            return false;
        }
    }

    const size_t lineCount = DebugDrawQueue::GetPolylineVertexCount(pointCount, bClosed) / 2u;
    if (!HasRoom(lineCount))
    {
        return false;
    }
    for (size_t lineIndex = 0; lineIndex < lineCount; ++lineIndex)
    {
        Line& line = m_Lines.emplace_back();
        line.P0 = points[lineIndex];
        line.P1 = points[(lineIndex + 1u) % pointCount];
        line.Color = color;
        line.RemainingSeconds = lifetimeSeconds;
        line.Depth = depth;
    }
    return true;
}

void PersistentDebugDrawQueue::Tick(float deltaSeconds, DebugDrawQueue& target)
{
    const float step = IsPositiveFinite(deltaSeconds) ? deltaSeconds : 0.0f;

    size_t writeIndex = 0;
    for (size_t readIndex = 0; readIndex < m_Lines.size(); ++readIndex)
    {
        Line& line = m_Lines[readIndex];
        target.AddLine(line.P0, line.P1, line.Color, line.Depth);
        line.RemainingSeconds -= step;
        if (line.RemainingSeconds > 0.0f)
        {
            if (writeIndex != readIndex)
            {
                m_Lines[writeIndex] = line;
            }
            ++writeIndex;
        }
    }
    m_Lines.resize(writeIndex);
}

void PersistentDebugDrawQueue::Clear()
{
    m_Lines.clear();
    m_bCapacityWarned = false;
}

size_t PersistentDebugDrawQueue::GetLineCount() const
{
    return m_Lines.size();
}

// ---------------------------------------------------------------------------
// DebugDrawQueue
// ---------------------------------------------------------------------------

Container::VariableArray<DebugLineVertex>& DebugDrawQueue::GetVertexList(DebugDrawDepth depth)
{
    return depth == DebugDrawDepth::Overlay ? m_OverlayVertices : m_Vertices;
}

bool DebugDrawQueue::ReserveVertices(DebugDrawDepth depth, size_t vertexCount)
{
    if (m_bSuppressed)
    {
        return false;
    }

    const bool bOverlay = depth == DebugDrawDepth::Overlay;
#if !NORVES_BUILD_DEVELOPMENT
    // 重ね描きの列は開発ビルドだけ（Release は第 2 のパイプラインを持たないので積まない）
    if (bOverlay)
    {
        return false;
    }
#endif
    bool& bWarned = bOverlay ? m_bOverlayCapacityWarned : m_bCapacityWarned;
    // 一度溢れた列は、Clear までの残りの形を（入る大きさでも）捨てる
    if (bWarned)
    {
        return false;
    }
    Container::VariableArray<DebugLineVertex>& vertices = GetVertexList(depth);
    const size_t maxVertices = bOverlay ? kMaxDebugOverlayLineVertices : kMaxDebugLineVertices;
    if (vertexCount <= maxVertices && vertices.size() <= maxVertices - vertexCount)
    {
        return true;
    }

    if (!bWarned)
    {
        NORVES_LOG_WARNING(
            "DebugDraw",
            "デバッグの線の頂点の上限を超えたので、このフレームの残りの線を捨てる。列=%s 今=%zu 上限=%zu",
            GetDepthName(depth),
            vertices.size(),
            maxVertices);
        bWarned = true;
    }
    return false;
}

void DebugDrawQueue::PushLine(DebugDrawDepth depth, const Math::Vector3& p0, const Math::Vector3& p1,
                              const Math::Vector4& color)
{
    Container::VariableArray<DebugLineVertex>& vertices = GetVertexList(depth);
    vertices.push_back(MakeVertex(p0, color));
    vertices.push_back(MakeVertex(p1, color));
}

void DebugDrawQueue::PushArc(DebugDrawDepth depth, const Math::Vector3& center, const Math::Vector3& axisU,
                             const Math::Vector3& axisV, float radius, float startAngle, float sweepAngle,
                             uint32_t segments, const Math::Vector4& color)
{
    const float stepAngle = sweepAngle / static_cast<float>(segments);
    Math::Vector3 previous = center + (axisU * std::cos(startAngle) + axisV * std::sin(startAngle)) * radius;
    for (uint32_t segmentIndex = 1; segmentIndex <= segments; ++segmentIndex)
    {
        const float angle = startAngle + stepAngle * static_cast<float>(segmentIndex);
        const Math::Vector3 current = center + (axisU * std::cos(angle) + axisV * std::sin(angle)) * radius;
        PushLine(depth, previous, current, color);
        previous = current;
    }
}

void DebugDrawQueue::AddLine(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color,
                             DebugDrawDepth depth)
{
    if (!ReserveVertices(depth, 2u))
    {
        return;
    }
    PushLine(depth, p0, p1, color);
}

void DebugDrawQueue::AddAABB(const Math::AABB& box, const Math::Vector4& color, DebugDrawDepth depth)
{
    if (!IsFinite(box.Min) || !IsFinite(box.Max))
    {
        return;
    }
    if (!ReserveVertices(depth, GetBoxVertexCount()))
    {
        return;
    }

    const Math::Vector3 corners[8] = {
        Math::Vector3(box.Min.x, box.Min.y, box.Min.z),
        Math::Vector3(box.Max.x, box.Min.y, box.Min.z),
        Math::Vector3(box.Max.x, box.Max.y, box.Min.z),
        Math::Vector3(box.Min.x, box.Max.y, box.Min.z),
        Math::Vector3(box.Min.x, box.Min.y, box.Max.z),
        Math::Vector3(box.Max.x, box.Min.y, box.Max.z),
        Math::Vector3(box.Max.x, box.Max.y, box.Max.z),
        Math::Vector3(box.Min.x, box.Max.y, box.Max.z)};

    PushLine(depth, corners[0], corners[1], color);
    PushLine(depth, corners[1], corners[2], color);
    PushLine(depth, corners[2], corners[3], color);
    PushLine(depth, corners[3], corners[0], color);

    PushLine(depth, corners[4], corners[5], color);
    PushLine(depth, corners[5], corners[6], color);
    PushLine(depth, corners[6], corners[7], color);
    PushLine(depth, corners[7], corners[4], color);

    PushLine(depth, corners[0], corners[4], color);
    PushLine(depth, corners[1], corners[5], color);
    PushLine(depth, corners[2], corners[6], color);
    PushLine(depth, corners[3], corners[7], color);
}

void DebugDrawQueue::AddSphere(const Math::Sphere& sphere, const Math::Vector4& color, DebugDrawDepth depth)
{
    AddSphere(sphere.Center, sphere.Radius, color, depth);
}

void DebugDrawQueue::AddSphere(const Math::Vector3& center, float radius, const Math::Vector4& color,
                               DebugDrawDepth depth)
{
    if (!IsPositiveFinite(radius) || !IsFinite(center))
    {
        return;
    }
    if (!ReserveVertices(depth, GetSphereVertexCount()))
    {
        return;
    }

    for (uint32_t segmentIndex = 0; segmentIndex < kSphereSegments; ++segmentIndex)
    {
        const float angle0 = kTwoPi * static_cast<float>(segmentIndex) / static_cast<float>(kSphereSegments);
        const float angle1 = kTwoPi * static_cast<float>(segmentIndex + 1u) / static_cast<float>(kSphereSegments);

        const float cos0 = std::cos(angle0);
        const float sin0 = std::sin(angle0);
        const float cos1 = std::cos(angle1);
        const float sin1 = std::sin(angle1);

        const Math::Vector3 xy0(center.x + radius * cos0, center.y + radius * sin0, center.z);
        const Math::Vector3 xy1(center.x + radius * cos1, center.y + radius * sin1, center.z);
        PushLine(depth, xy0, xy1, color);

        const Math::Vector3 yz0(center.x, center.y + radius * cos0, center.z + radius * sin0);
        const Math::Vector3 yz1(center.x, center.y + radius * cos1, center.z + radius * sin1);
        PushLine(depth, yz0, yz1, color);

        const Math::Vector3 zx0(center.x + radius * sin0, center.y, center.z + radius * cos0);
        const Math::Vector3 zx1(center.x + radius * sin1, center.y, center.z + radius * cos1);
        PushLine(depth, zx0, zx1, color);
    }
}

void DebugDrawQueue::AddOBB(const Math::OBB& box, const Math::Vector4& color, DebugDrawDepth depth)
{
    if (!IsFinite(box.Center) || !IsFinite(box.HalfExtents)
        || !IsFinite(box.Axes[0]) || !IsFinite(box.Axes[1]) || !IsFinite(box.Axes[2]))
    {
        return;
    }
    const Math::Vector3& half = box.HalfExtents;
    if (half.x < 0.0f || half.y < 0.0f || half.z < 0.0f
        || (half.x == 0.0f && half.y == 0.0f && half.z == 0.0f))
    {
        return;
    }
    if (!ReserveVertices(depth, GetBoxVertexCount()))
    {
        return;
    }

    const Math::Vector3 ax = box.Axes[0] * half.x;
    const Math::Vector3 ay = box.Axes[1] * half.y;
    const Math::Vector3 az = box.Axes[2] * half.z;
    // 角の並びは AddAABB と同じ（x・y・z の符号が −−−, +−−, ++−, −+−, −−+, +−+, +++, −++）
    const Math::Vector3 corners[8] = {
        box.Center - ax - ay - az,
        box.Center + ax - ay - az,
        box.Center + ax + ay - az,
        box.Center - ax + ay - az,
        box.Center - ax - ay + az,
        box.Center + ax - ay + az,
        box.Center + ax + ay + az,
        box.Center - ax + ay + az};

    PushLine(depth, corners[0], corners[1], color);
    PushLine(depth, corners[1], corners[2], color);
    PushLine(depth, corners[2], corners[3], color);
    PushLine(depth, corners[3], corners[0], color);

    PushLine(depth, corners[4], corners[5], color);
    PushLine(depth, corners[5], corners[6], color);
    PushLine(depth, corners[6], corners[7], color);
    PushLine(depth, corners[7], corners[4], color);

    PushLine(depth, corners[0], corners[4], color);
    PushLine(depth, corners[1], corners[5], color);
    PushLine(depth, corners[2], corners[6], color);
    PushLine(depth, corners[3], corners[7], color);
}

void DebugDrawQueue::AddCapsule(const Math::Capsule& capsule, const Math::Vector4& color, DebugDrawDepth depth)
{
    AddCapsule(capsule.PointA, capsule.PointB, capsule.Radius, color, depth);
}

void DebugDrawQueue::AddCapsule(const Math::Vector3& a, const Math::Vector3& b, float radius,
                                const Math::Vector4& color, DebugDrawDepth depth)
{
    if (!IsPositiveFinite(radius) || !IsFinite(a) || !IsFinite(b))
    {
        return;
    }

    const Math::Vector3 axis = b - a;
    const float axisLength = axis.Length();
    if (!(axisLength >= kMinDirectionLength))
    {
        // 両端がほぼ同じなら球として描く
        AddSphere(a, radius, color, depth);
        return;
    }
    if (!ReserveVertices(depth, GetCapsuleVertexCount()))
    {
        return;
    }

    const Math::Vector3 n = axis / axisLength;
    Math::Vector3 u;
    Math::Vector3 v;
    MakeOrthonormalBasis(n, u, v);

    // 両端の輪
    PushArc(depth, a, u, v, radius, 0.0f, kTwoPi, kCapsuleSegments, color);
    PushArc(depth, b, u, v, radius, 0.0f, kTwoPi, kCapsuleSegments, color);

    // 側面の 4 本
    PushLine(depth, a + u * radius, b + u * radius, color);
    PushLine(depth, a - u * radius, b - u * radius, color);
    PushLine(depth, a + v * radius, b + v * radius, color);
    PushLine(depth, a - v * radius, b - v * radius, color);

    // 両端の半球の弧（u–n と v–n の 2 面の半円）
    constexpr uint32_t kHalfSegments = kCapsuleSegments / 2u;
    const Math::Vector3 negativeN = n * -1.0f;
    PushArc(depth, b, u, n, radius, 0.0f, Math::Constants::PI, kHalfSegments, color);
    PushArc(depth, b, v, n, radius, 0.0f, Math::Constants::PI, kHalfSegments, color);
    PushArc(depth, a, u, negativeN, radius, 0.0f, Math::Constants::PI, kHalfSegments, color);
    PushArc(depth, a, v, negativeN, radius, 0.0f, Math::Constants::PI, kHalfSegments, color);
}

void DebugDrawQueue::AddArrow(const Math::Vector3& from, const Math::Vector3& to, const Math::Vector4& color,
                              float headSize, DebugDrawDepth depth)
{
    if (!IsFinite(from) || !IsFinite(to) || !std::isfinite(headSize))
    {
        return;
    }
    const Math::Vector3 shaft = to - from;
    const float length = shaft.Length();
    if (!(length >= kMinDirectionLength))
    {
        return;
    }
    if (!ReserveVertices(depth, GetArrowVertexCount()))
    {
        return;
    }

    const Math::Vector3 direction = shaft / length;
    Math::Vector3 u;
    Math::Vector3 v;
    MakeOrthonormalBasis(direction, u, v);

    const float head = headSize > 0.0f ? headSize : length * 0.2f;
    const Math::Vector3 base = to - direction * head;
    const float spread = head * 0.5f;

    PushLine(depth, from, to, color);
    PushLine(depth, to, base + u * spread, color);
    PushLine(depth, to, base - u * spread, color);
    PushLine(depth, to, base + v * spread, color);
    PushLine(depth, to, base - v * spread, color);
}

void DebugDrawQueue::AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color,
                                 bool bClosed, DebugDrawDepth depth)
{
    if (points == nullptr || pointCount < 2u)
    {
        return;
    }
    for (size_t pointIndex = 0; pointIndex < pointCount; ++pointIndex)
    {
        if (!IsFinite(points[pointIndex]))
        {
            return;
        }
    }

    const size_t vertexCount = GetPolylineVertexCount(pointCount, bClosed);
    if (!ReserveVertices(depth, vertexCount))
    {
        return;
    }
    const size_t lineCount = vertexCount / 2u;
    for (size_t lineIndex = 0; lineIndex < lineCount; ++lineIndex)
    {
        PushLine(depth, points[lineIndex], points[(lineIndex + 1u) % pointCount], color);
    }
}

void DebugDrawQueue::AddCircle(const Math::Vector3& center, const Math::Vector3& normal, float radius,
                               const Math::Vector4& color, uint32_t segments, DebugDrawDepth depth)
{
    if (segments < 3u || !IsPositiveFinite(radius) || !IsFinite(center) || !IsFinite(normal))
    {
        return;
    }
    const float normalLength = normal.Length();
    if (!(normalLength >= kMinDirectionLength))
    {
        return;
    }
    if (!ReserveVertices(depth, static_cast<size_t>(segments) * 2u))
    {
        return;
    }

    Math::Vector3 u;
    Math::Vector3 v;
    MakeOrthonormalBasis(normal / normalLength, u, v);
    PushArc(depth, center, u, v, radius, 0.0f, kTwoPi, segments, color);
}

void DebugDrawQueue::Clear()
{
    m_Vertices.clear();
    m_OverlayVertices.clear();
    m_bCapacityWarned = false;
    m_bOverlayCapacityWarned = false;
}

const Container::VariableArray<DebugLineVertex>& DebugDrawQueue::GetVertices() const
{
    return m_Vertices;
}

size_t DebugDrawQueue::GetVertexCount() const
{
    return m_Vertices.size();
}

const Container::VariableArray<DebugLineVertex>& DebugDrawQueue::GetOverlayVertices() const
{
    return m_OverlayVertices;
}

size_t DebugDrawQueue::GetOverlayVertexCount() const
{
    return m_OverlayVertices.size();
}

PersistentDebugDrawQueue& DebugDrawQueue::GetPersistent()
{
    return m_Persistent;
}

const PersistentDebugDrawQueue& DebugDrawQueue::GetPersistent() const
{
    return m_Persistent;
}

void DebugDrawQueue::TickPersistent(float deltaSeconds)
{
    m_Persistent.Tick(deltaSeconds, *this);
}

NorvesLib::Debug::DebugLabelQueue& DebugDrawQueue::GetLabels()
{
    return m_Labels;
}

const NorvesLib::Debug::DebugLabelQueue& DebugDrawQueue::GetLabels() const
{
    return m_Labels;
}

bool DebugDrawQueue::AddLabel(const Math::Vector3& position, const char* text, const Math::Vector4& color)
{
    // 抑止と受け付けの判定は文字のキュー自身が持つ
    return m_Labels.AddLabel(position, text, color);
}

NorvesLib::Debug::VisFlagSet& DebugDrawQueue::GetVisFlags()
{
    return m_VisFlags;
}

const NorvesLib::Debug::VisFlagSet& DebugDrawQueue::GetVisFlags() const
{
    return m_VisFlags;
}

bool DebugDrawQueue::IsVisEnabled(NorvesLib::Debug::VisFlag flag) const
{
    return !m_bSuppressed && m_VisFlags.IsEnabled(flag);
}

void DebugDrawQueue::SetSuppressed(bool bSuppressed)
{
    m_bSuppressed = bSuppressed;
    // 文字のキューにも抑止を渡す（GetLabels().AddLabel を直に呼んでも積まれない）
    m_Labels.SetSuppressed(bSuppressed);
    if (bSuppressed)
    {
        m_Vertices.clear();
        m_OverlayVertices.clear();
    }
}

bool DebugDrawQueue::IsSuppressed() const
{
    return m_bSuppressed;
}

void DebugDrawQueue::SetCullOrigin(const Math::Vector3& origin)
{
    if (!IsFinite(origin))
    {
        return;
    }
    m_CullOrigin = origin;
    m_bHasCullOrigin = true;
}

void DebugDrawQueue::ClearCullOrigin()
{
    m_bHasCullOrigin = false;
}

bool DebugDrawQueue::TryGetCullOrigin(Math::Vector3& outOrigin) const
{
    if (!m_bHasCullOrigin)
    {
        return false;
    }
    outOrigin = m_CullOrigin;
    return true;
}

void DebugDrawQueue::SetViewPoseOverride(const Math::Vector3& position, const Math::Vector3& forward,
                                         const Math::Vector3& up, const Math::Vector3& right)
{
    m_ViewPosition = position;
    m_ViewForward = forward;
    m_ViewUp = up;
    m_ViewRight = right;
    m_bHasViewPoseOverride = true;
}

void DebugDrawQueue::ClearViewPoseOverride()
{
    m_bHasViewPoseOverride = false;
}

bool DebugDrawQueue::ApplyViewPoseOverride(CameraProxy& camera) const
{
    if (!m_bHasViewPoseOverride)
    {
        return false;
    }
    // FreeFlyCameraController::ApplyTo が書くのと同じ値（位置・前・上・右）だけを書く
    camera.PositionX = m_ViewPosition.x;
    camera.PositionY = m_ViewPosition.y;
    camera.PositionZ = m_ViewPosition.z;
    camera.ForwardX = m_ViewForward.x;
    camera.ForwardY = m_ViewForward.y;
    camera.ForwardZ = m_ViewForward.z;
    camera.UpX = m_ViewUp.x;
    camera.UpY = m_ViewUp.y;
    camera.UpZ = m_ViewUp.z;
    camera.RightX = m_ViewRight.x;
    camera.RightY = m_ViewRight.y;
    camera.RightZ = m_ViewRight.z;
    return true;
}

} // namespace NorvesLib::Core::Rendering
