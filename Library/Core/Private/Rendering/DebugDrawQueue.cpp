#include "Rendering/DebugDrawQueue.h"
#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"
#include <cmath>

// 新しい形・持続・文字・可視化・カメラの処理は開発ビルドに限る。
// 既存の線と撮影時の抑止は全構成で使う。
#if NORVES_BUILD_DEVELOPMENT
#include "Rendering/SceneProxy.h"
#endif

namespace NorvesLib::Core::Rendering
{

namespace
{

constexpr float kTwoPi = 2.0f * Math::Constants::PI;
#if NORVES_BUILD_DEVELOPMENT
/// これより短い軸・線は向きを決められないとみなす
constexpr float kMinDirectionLength = 1.0e-5f;
#endif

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

bool IsPositiveFinite(float value)
{
    return std::isfinite(value) && value > 0.0f;
}

#if NORVES_BUILD_DEVELOPMENT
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
#endif

#if NORVES_ENABLE_LOGGING
const char* GetDepthName(DebugDrawDepth depth)
{
    return depth == DebugDrawDepth::Overlay ? "Overlay" : "Tested";
}
#endif

} // namespace

// ---------------------------------------------------------------------------
// PersistentDebugDrawQueue
// ---------------------------------------------------------------------------

#if NORVES_BUILD_DEVELOPMENT
bool PersistentDebugDrawQueue::HasRoom(size_t count)
{
    if (count <= static_cast<size_t>(kMaxPersistentLines) && m_LineCount <= kMaxPersistentLines - count)
    {
        return true;
    }
    if (!m_bCapacityWarned)
    {
        NORVES_LOG_WARNING(
            "DebugDraw",
            "持続のデバッグの線の上限を超えたので、足そうとした線を捨てる。今=%zu 足す=%zu 上限=%u",
            m_LineCount,
            count,
            kMaxPersistentLines);
        m_bCapacityWarned = true;
    }
    return false;
}
#endif

bool PersistentDebugDrawQueue::AddLine(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color,
                                       float lifetimeSeconds, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
    const Math::Vector3 points[] = {p0, p1};
    return AddPolyline(points, 2u, color, lifetimeSeconds, false, depth);
#else
    (void)p0;
    (void)p1;
    (void)color;
    (void)lifetimeSeconds;
    (void)depth;
    return false;
#endif
}

bool PersistentDebugDrawQueue::AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color,
                                           float lifetimeSeconds, bool bClosed, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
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

    bClosed = bClosed && pointCount >= 3u;
    const size_t lineCount = bClosed ? pointCount : pointCount - 1u;
    if (!HasRoom(lineCount))
    {
        return false;
    }

    m_Shapes.push_back({m_Points.size(), pointCount, color, lifetimeSeconds, depth, bClosed});
    try
    {
        m_Points.insert(m_Points.end(), points, points + pointCount);
    }
    catch (...)
    {
        m_Shapes.pop_back();
        throw;
    }
    m_LineCount += lineCount;
    return true;
#else
    (void)points;
    (void)pointCount;
    (void)color;
    (void)lifetimeSeconds;
    (void)bClosed;
    (void)depth;
    return false;
#endif
}

void PersistentDebugDrawQueue::Tick(float deltaSeconds, DebugDrawQueue& target)
{
#if NORVES_BUILD_DEVELOPMENT
    const float step = IsPositiveFinite(deltaSeconds) ? deltaSeconds : 0.0f;

    // 転送を先に済ませ、描画先の確保に失敗しても持続キューの詰め替えを途中にしない。
    for (const Shape& shape : m_Shapes)
    {
        target.AddPolyline(m_Points.data() + shape.PointOffset, shape.PointCount, shape.Color, shape.bClosed,
                           shape.Depth);
    }

    size_t writeShapeIndex = 0;
    size_t writePointIndex = 0;
    for (Shape shape : m_Shapes)
    {
        shape.RemainingSeconds -= step;
        if (shape.RemainingSeconds <= 0.0f)
        {
            m_LineCount -= shape.bClosed ? shape.PointCount : shape.PointCount - 1u;
            continue;
        }

        if (writePointIndex != shape.PointOffset)
        {
            for (size_t pointIndex = 0; pointIndex < shape.PointCount; ++pointIndex)
            {
                m_Points[writePointIndex + pointIndex] = m_Points[shape.PointOffset + pointIndex];
            }
        }
        shape.PointOffset = writePointIndex;
        writePointIndex += shape.PointCount;
        m_Shapes[writeShapeIndex++] = shape;
    }
    m_Shapes.resize(writeShapeIndex);
    m_Points.resize(writePointIndex);
#else
    (void)deltaSeconds;
    (void)target;
#endif
}

void PersistentDebugDrawQueue::Clear()
{
    m_Points.clear();
    m_Shapes.clear();
    m_LineCount = 0;
    m_bCapacityWarned = false;
}

size_t PersistentDebugDrawQueue::GetLineCount() const
{
    return m_LineCount;
}

// ---------------------------------------------------------------------------
// DebugDrawQueue
// ---------------------------------------------------------------------------

Container::VariableArray<DebugLineVertex>& DebugDrawQueue::GetVertexList(DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
    return depth == DebugDrawDepth::Overlay ? m_OverlayVertices : m_Vertices;
#else
    (void)depth;
    return m_Vertices;
#endif
}

bool DebugDrawQueue::ReserveVertices(DebugDrawDepth depth, size_t vertexCount)
{
    if (m_bSuppressed)
    {
        return false;
    }

#if NORVES_BUILD_DEVELOPMENT
    const bool bOverlay = depth == DebugDrawDepth::Overlay;
    bool& bWarned = bOverlay ? m_bOverlayCapacityWarned : m_bCapacityWarned;
#else
    // 重ね描きの列は開発ビルドだけ（Release は第 2 のパイプラインを持たないので積まない）
    if (depth == DebugDrawDepth::Overlay)
    {
        return false;
    }
    bool& bWarned = m_bCapacityWarned;
#endif
    // 一度溢れた列は、Clear までの残りの形を（入る大きさでも）捨てる
    if (bWarned)
    {
        return false;
    }
#if NORVES_BUILD_DEVELOPMENT
    Container::VariableArray<DebugLineVertex>& vertices = GetVertexList(depth);
    const size_t maxVertices = bOverlay ? kMaxDebugOverlayLineVertices : kMaxDebugLineVertices;
#else
    Container::VariableArray<DebugLineVertex>& vertices = m_Vertices;
    const size_t maxVertices = kMaxDebugLineVertices;
#endif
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

#if NORVES_BUILD_DEVELOPMENT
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
#endif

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
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)box;
    (void)color;
    (void)depth;
#endif
}

void DebugDrawQueue::AddCapsule(const Math::Capsule& capsule, const Math::Vector4& color, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
    AddCapsule(capsule.PointA, capsule.PointB, capsule.Radius, color, depth);
#else
    (void)capsule;
    (void)color;
    (void)depth;
#endif
}

void DebugDrawQueue::AddCapsule(const Math::Vector3& a, const Math::Vector3& b, float radius,
                                const Math::Vector4& color, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)a;
    (void)b;
    (void)radius;
    (void)color;
    (void)depth;
#endif
}

void DebugDrawQueue::AddArrow(const Math::Vector3& from, const Math::Vector3& to, const Math::Vector4& color,
                              float headSize, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)from;
    (void)to;
    (void)color;
    (void)headSize;
    (void)depth;
#endif
}

void DebugDrawQueue::AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color,
                                 bool bClosed, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)points;
    (void)pointCount;
    (void)color;
    (void)bClosed;
    (void)depth;
#endif
}

void DebugDrawQueue::AddCircle(const Math::Vector3& center, const Math::Vector3& normal, float radius,
                               const Math::Vector4& color, uint32_t segments, DebugDrawDepth depth)
{
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)center;
    (void)normal;
    (void)radius;
    (void)color;
    (void)segments;
    (void)depth;
#endif
}

void DebugDrawQueue::Clear()
{
    m_Vertices.clear();
#if NORVES_BUILD_DEVELOPMENT
    m_OverlayVertices.clear();
#endif
    m_bCapacityWarned = false;
#if NORVES_BUILD_DEVELOPMENT
    m_bOverlayCapacityWarned = false;
#endif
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
#if NORVES_BUILD_DEVELOPMENT
    m_Persistent.Tick(deltaSeconds, *this);
#else
    (void)deltaSeconds;
#endif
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
#if NORVES_BUILD_DEVELOPMENT
    // 抑止と受け付けの判定は文字のキュー自身が持つ
    return m_Labels.AddLabel(position, text, color);
#else
    (void)position;
    (void)text;
    (void)color;
    return false;
#endif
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
#if NORVES_BUILD_DEVELOPMENT
    return !m_bSuppressed && m_VisFlags.IsEnabled(flag);
#else
    (void)flag;
    return false;
#endif
}

void DebugDrawQueue::SetSuppressed(bool bSuppressed)
{
    m_bSuppressed = bSuppressed;
    // 文字のキューにも抑止を渡す（GetLabels().AddLabel を直に呼んでも積まれない）
    m_Labels.SetSuppressed(bSuppressed);
    if (bSuppressed)
    {
        m_Vertices.clear();
#if NORVES_BUILD_DEVELOPMENT
        m_OverlayVertices.clear();
#endif
    }
}

bool DebugDrawQueue::IsSuppressed() const
{
    return m_bSuppressed;
}

void DebugDrawQueue::SetCullOrigin(const Math::Vector3& origin)
{
#if NORVES_BUILD_DEVELOPMENT
    if (!IsFinite(origin))
    {
        return;
    }
    m_CullOrigin = origin;
    m_bHasCullOrigin = true;
#else
    (void)origin;
#endif
}

void DebugDrawQueue::ClearCullOrigin()
{
    m_bHasCullOrigin = false;
}

bool DebugDrawQueue::TryGetCullOrigin(Math::Vector3& outOrigin) const
{
#if NORVES_BUILD_DEVELOPMENT
    if (!m_bHasCullOrigin)
    {
        return false;
    }
    outOrigin = m_CullOrigin;
    return true;
#else
    (void)outOrigin;
    return false;
#endif
}

void DebugDrawQueue::SetViewPoseOverride(const Math::Vector3& position, const Math::Vector3& forward,
                                         const Math::Vector3& up, const Math::Vector3& right)
{
#if NORVES_BUILD_DEVELOPMENT
    m_ViewPosition = position;
    m_ViewForward = forward;
    m_ViewUp = up;
    m_ViewRight = right;
    m_bHasViewPoseOverride = true;
#else
    (void)position;
    (void)forward;
    (void)up;
    (void)right;
#endif
}

void DebugDrawQueue::ClearViewPoseOverride()
{
    m_bHasViewPoseOverride = false;
}

bool DebugDrawQueue::ApplyViewPoseOverride(CameraProxy& camera) const
{
#if NORVES_BUILD_DEVELOPMENT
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
#else
    (void)camera;
    return false;
#endif
}

} // namespace NorvesLib::Core::Rendering
