#pragma once

#include "Container/VariableArray.h"
#include "Debug/DebugLabelQueue.h"
#include "Debug/DebugVisFlags.h"
#include "Math/GeometryTypes.h"
#include "Math/Vector3.h"
#include "Math/Vector4.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{

struct DebugLineVertex
{
    float Position[3];
    float Color[4];
};

/// 線を深度で隠すか
enum class DebugDrawDepth : uint8_t
{
    Tested,  ///< シーンの深度で隠れる（既定）
    Overlay, ///< 深度を無視していつも上に重ねる
};

class DebugDrawQueue;
struct CameraProxy;

/// 線と折れ線を形ごとに保持する持続描画のキュー。GameThread のフレームで寿命を減らす
class PersistentDebugDrawQueue
{
public:
    static constexpr uint32_t kMaxPersistentLines = 1u << 13;

    /// 寿命が非有限か 0 以下・点が非有限・上限を超えるなら false（上限は警告を 1 回）
    bool AddLine(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color, float lifetimeSeconds,
                 DebugDrawDepth depth = DebugDrawDepth::Tested);
    /// 点の列を結ぶ（bClosed なら最後と最初も結ぶ。3 点以上のときだけ）。全部が入らなければ何も足さず false
    bool AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color, float lifetimeSeconds,
                     bool bClosed = false, DebugDrawDepth depth = DebugDrawDepth::Tested);
    /// 形ごとに target へ積み、寿命を deltaSeconds（負・非有限は 0 とみなす）減らして尽きた形と点を消す
    void Tick(float deltaSeconds, DebugDrawQueue& target);
    void Clear();
    size_t GetLineCount() const;

private:
    struct Shape
    {
        size_t PointOffset;
        size_t PointCount;
        Math::Vector4 Color;
        float RemainingSeconds;
        DebugDrawDepth Depth;
        bool bClosed;
    };

    /// 上限まで count 本入るか。入らなければ警告を 1 回だけ出して false
    bool HasRoom(size_t count);

    // 点は登録順に並べ、形が消えたときに残った点と形を前へ詰める
    Container::VariableArray<Math::Vector3> m_Points;
    Container::VariableArray<Shape> m_Shapes;
    size_t m_LineCount = 0;
    bool m_bCapacityWarned = false;
};

/// デバッグの線のキュー（GameThread で積み、RenderingCoordinator が FramePacket へ写して消す）
class DebugDrawQueue
{
public:
    static constexpr uint32_t kMaxDebugLineVertices = 1u << 16;
    /// 重ね描き（深度の試験なし）の列の上限
    static constexpr uint32_t kMaxDebugOverlayLineVertices = 1u << 14;
    static constexpr uint32_t kSphereSegments = 24;
    /// AddCircle の既定の分割
    static constexpr uint32_t kCircleSegments = 32;
    /// カプセルの輪の分割（偶数）
    static constexpr uint32_t kCapsuleSegments = 16;
    /// 矢じりの線の数
    static constexpr uint32_t kArrowHeadLines = 4;

    static_assert((kCapsuleSegments % 2u) == 0u, "カプセルの輪の分割は偶数にする");

    // 形ごとに積む頂点の数（呼ぶ側の見積もりに使う）
    static constexpr uint32_t GetSphereVertexCount() { return kSphereSegments * 3u * 2u; }
    /// AABB と OBB
    static constexpr uint32_t GetBoxVertexCount() { return 12u * 2u; }
    static constexpr uint32_t GetCircleVertexCount(uint32_t segments) { return segments * 2u; }
    static constexpr uint32_t GetCapsuleVertexCount() { return (kCapsuleSegments * 4u + 4u) * 2u; }
    static constexpr uint32_t GetArrowVertexCount() { return (1u + kArrowHeadLines) * 2u; }
    /// 2 点未満は 0。閉じるのは 3 点以上のとき
    static constexpr size_t GetPolylineVertexCount(size_t pointCount, bool bClosed)
    {
        if (pointCount < 2u)
        {
            return 0u;
        }
        const size_t lineCount = (pointCount - 1u) + ((bClosed && pointCount >= 3u) ? 1u : 0u);
        return lineCount * 2u;
    }

    void AddLine(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color,
                 DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddAABB(const Math::AABB& box, const Math::Vector4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddSphere(const Math::Sphere& sphere, const Math::Vector4& color,
                   DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddSphere(const Math::Vector3& center, float radius, const Math::Vector4& color,
                   DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddOBB(const Math::OBB& box, const Math::Vector4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddCapsule(const Math::Capsule& capsule, const Math::Vector4& color,
                    DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddCapsule(const Math::Vector3& a, const Math::Vector3& b, float radius, const Math::Vector4& color,
                    DebugDrawDepth depth = DebugDrawDepth::Tested);
    /// headSize が 0 以下なら長さの 0.2 倍
    void AddArrow(const Math::Vector3& from, const Math::Vector3& to, const Math::Vector4& color, float headSize = 0.0f,
                  DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddPolyline(const Math::Vector3* points, size_t pointCount, const Math::Vector4& color, bool bClosed = false,
                     DebugDrawDepth depth = DebugDrawDepth::Tested);
    void AddCircle(const Math::Vector3& center, const Math::Vector3& normal, float radius, const Math::Vector4& color,
                   uint32_t segments = kCircleSegments, DebugDrawDepth depth = DebugDrawDepth::Tested);

    /// 線の 2 つの列と警告の印だけを消す（持続のキュー・文字・切り替え・抑止は残す）。RenderingCoordinator が FramePacket へ写した直後に呼ぶ
    void Clear();

    /// 深度ありの列
    const Container::VariableArray<DebugLineVertex>& GetVertices() const;
    size_t GetVertexCount() const;
    /// 重ね描きの列
    const Container::VariableArray<DebugLineVertex>& GetOverlayVertices() const;
    size_t GetOverlayVertexCount() const;

    PersistentDebugDrawQueue& GetPersistent();
    const PersistentDebugDrawQueue& GetPersistent() const;
    /// 持続の形を自分の列へ積み、寿命を減らす（ApplicationProcessor が毎フレーム 1 回呼ぶ）
    void TickPersistent(float deltaSeconds);

    NorvesLib::Debug::DebugLabelQueue& GetLabels();
    const NorvesLib::Debug::DebugLabelQueue& GetLabels() const;
    /// GetLabels().AddLabel と同じ（抑止中・受け付けていないなら false）
    bool AddLabel(const Math::Vector3& position, const char* text, const Math::Vector4& color);

    NorvesLib::Debug::VisFlagSet& GetVisFlags();
    const NorvesLib::Debug::VisFlagSet& GetVisFlags() const;
    /// 抑止中は false（各機能はこれが真のときだけ描く）
    bool IsVisEnabled(NorvesLib::Debug::VisFlag flag) const;

    /// 真の間は線・文字を受け付けない（撮影の間）。文字のキューにも渡す。真にしたとき、今ある線の 2 列と文字も消す
    void SetSuppressed(bool bSuppressed);
    bool IsSuppressed() const;

    /// 距離で間引く機能（物理の形など）が使う中心。デバッグのフリーカメラが有効な間だけその位置を置く（無ければ主カメラの位置を使う）
    void SetCullOrigin(const Math::Vector3& origin);
    void ClearCullOrigin();
    /// 置かれていれば outOrigin に書いて true
    bool TryGetCullOrigin(Math::Vector3& outOrigin) const;

    /// デバッグのフリーカメラが OnPreRender で主カメラへ書く姿勢（位置・前・上・右）。有効な間だけ置く。
    /// 主カメラの上書きより先に描く文字の投影を、描画に使う主カメラの姿勢にそろえるために使う
    void SetViewPoseOverride(const Math::Vector3& position, const Math::Vector3& forward, const Math::Vector3& up,
                             const Math::Vector3& right);
    void ClearViewPoseOverride();
    /// 置かれていれば camera の位置と向きを書き換えて true（それ以外の値は変えない）
    bool ApplyViewPoseOverride(CameraProxy& camera) const;

private:
    /// 抑止中・その列に vertexCount が入らない・その列が既に溢れたなら false（溢れたときは列ごとに 1 回だけ警告し、
    /// Clear まで残りの形を捨てる）。Release では重ね描きの列へは積まない
    bool ReserveVertices(DebugDrawDepth depth, size_t vertexCount);
    /// 確保済みの前提で 1 本積む
    void PushLine(DebugDrawDepth depth, const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector4& color);
    /// 中心・半径・正規直交の 2 軸で、角度 startAngle から sweepAngle までを segments 本の弦で積む（確保済みの前提）
    void PushArc(DebugDrawDepth depth, const Math::Vector3& center, const Math::Vector3& axisU,
                 const Math::Vector3& axisV, float radius, float startAngle, float sweepAngle, uint32_t segments,
                 const Math::Vector4& color);
    Container::VariableArray<DebugLineVertex>& GetVertexList(DebugDrawDepth depth);

    Container::VariableArray<DebugLineVertex> m_Vertices;
    Container::VariableArray<DebugLineVertex> m_OverlayVertices;
    bool m_bCapacityWarned = false;
    bool m_bOverlayCapacityWarned = false;
    bool m_bSuppressed = false;
    bool m_bHasCullOrigin = false;
    Math::Vector3 m_CullOrigin;
    bool m_bHasViewPoseOverride = false;
    Math::Vector3 m_ViewPosition;
    Math::Vector3 m_ViewForward;
    Math::Vector3 m_ViewUp;
    Math::Vector3 m_ViewRight;
    PersistentDebugDrawQueue m_Persistent;
    NorvesLib::Debug::DebugLabelQueue m_Labels;
    NorvesLib::Debug::VisFlagSet m_VisFlags;
};

} // namespace NorvesLib::Core::Rendering
