// ショットの被写体とピントの移動方法を指定する。
#pragma once

#include "Cinematic/CinematicTypes.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Scene/PhysicsHandles.h"
#include "Text/IdentityPool.h"

namespace NorvesLib::Core
{
    class World;
    namespace Scene
    {
        class SceneQuery;
    }
    namespace Rendering
    {
        struct CameraProxy;
    }
}

namespace NorvesLib::Modules::Cinematic
{
    enum class FocusMode : uint8_t
    {
        Manual,
        TrackEntity,
        TrackPoint,
        TrackSocket,
        Raycast,
    };

    struct FocusSettings
    {
        FocusMode Mode = FocusMode::Manual;
        float ManualDistance = 0.0f;        ///< 手動のピント距離（m）。0 以下でピンホール。
        uint64_t TargetObjectId = 0;        ///< 追従するエンティティの ObjectId。
        Math::Vector3 TargetOffset;         ///< エンティティまたはソケットのローカル座標。
        Math::Vector3 TargetPoint;          ///< 点を追従するときのワールド座標。
        Core::Identity SocketName;          ///< 追従する骨格のソケット名。
        float RaycastMaxDistance = 1000.0f; ///< レイが届く最大距離（m）。
        float SmoothTimeSeconds = 0.0f;     ///< ディオプター空間の臨界減衰の時定数。0 で即時。
        float RackDurationSeconds = 0.0f;   ///< 対象の切り替えにかける秒数。0 でラック無効。
        BlendCurve RackCurve = BlendCurve::EaseInOut;
    };

    struct FocusContext
    {
        const Core::World* World = nullptr;
        const Core::Scene::SceneQuery* SceneQuery = nullptr;
    };

    class FocusController
    {
    public:
        /// 履歴を消し、次に目標が得られたフレームでピントを合わせる。
        void Reset();

        /// ゲームスレッドで実時間の経過秒数を渡し、光軸方向のピント距離（m）を得る。0 はピンホール。
        float Update(const FocusSettings& settings, const FocusContext& context,
                     const Core::Rendering::CameraProxy& camera, float unscaledDeltaSeconds);
        [[nodiscard]] float GetCurrentDistance() const;

    private:
        // モードが使う識別値だけを埋める。対象自身の移動ではラックをやり直さない。
        struct TargetIdentity
        {
            FocusMode Mode = FocusMode::Manual;
            const Core::World* World = nullptr;
            uint64_t ObjectId = 0;
            uint64_t SocketHash = 0;
            Math::Vector3 Point;
            float ManualDistance = 0.0f;
            Core::EntityHandle RayEntity;
            Core::Scene::ColliderHandle RayCollider;
            bool operator==(const TargetIdentity&) const = default;
        };

        static bool ResolveDistance(const FocusSettings& settings, const FocusContext& context,
                                    const Core::Rendering::CameraProxy& camera, TargetIdentity& identity, float& distance);

        TargetIdentity m_PreviousTarget;
        float m_TargetDistance = 0.0f;
        double m_CurrentDiopters = 0.0;   // 0 はまだ目標が決まっていない状態。
        double m_Velocity = 0.0;
        double m_RackStartDiopters = 0.0; // 0 はラック無効。
        double m_RackElapsedSeconds = 0.0;
    };
} // namespace NorvesLib::Modules::Cinematic
