#pragma once
#include "Camera/CameraCollisionSolver.h"
#include "Container/Span.h"
#include "Math/Vector3.h"
namespace Game::Gameplay
{
    // 遊びのカメラの視野角の上限（度）。プロファイルの読み込みと利用者の倍率の両方で使う。
    inline constexpr float kFollowCameraMaximumFov = 150.0f;

    struct FollowCameraProfile
    {
        NorvesLib::Math::Vector3 PositionHalfLives{.08f, .18f, .08f};
        float YawReturnDelay = 1.5f, YawHalfLife = .3f, MinimumYawSpeed = .25f;
        float SpeedReference = 6, ArmGain = .5f, FovGain = 6, BaseFov = 60, FovHalfLife = .2f;
        float SpeedEffectsStrength = .5f, MaximumArmLength = 12;
        float FocusHalfLife = .2f, MaximumFocusDistance = 50;
        float FadeStart = .4f, FadeEnd = 1;
        float TraumaDecay = 1.5f, ShakeStrength = .5f;
        NorvesLib::Math::Vector3 ShakeDegrees{1.5f, 1, .5f};
        float LockBias = .35f, LockBreakDegrees = 2, LockArmGain = .25f;
        // しがみつき中にヨーが対象の向きを追う低域通過の半減期（秒）。
        float ClingYawHalfLife = .25f;
        // しがみつき中のヨーの角速度上限（度/秒）。角速度の1秒あたりの変化の上限にも使う。
        float ClingMaximumYawSpeed = 90;
        bool bAutoFocus = false;
        NorvesLib::Core::Camera::CameraCollisionSettings Collision;
    };

    // 利用者のアクセシビリティ設定から遊びのカメラに掛ける倍率。既定の 1 では作品の値のまま。
    struct FollowCameraAccessibility
    {
        float FovScale = 1.0f;          // 0.75〜1.5。BaseFov に掛ける
        float ShakeScale = 1.0f;        // 0〜1。ShakeStrength に掛ける
        float SpeedEffectsScale = 1.0f; // 0〜1。SpeedEffectsStrength に掛ける
        bool operator==(const FollowCameraAccessibility&) const = default;
    };

    // 非有限の倍率は 1 に戻し、有限の倍率はそれぞれの範囲に収める。
    FollowCameraAccessibility SanitizeFollowCameraAccessibility(const FollowCameraAccessibility& value);
    // 倍率を範囲に収め、基準の視野角・揺れ・速度の演出だけに掛けた写しを返す。基準の視野角は上限に収める。
    FollowCameraProfile ApplyFollowCameraAccessibility(const FollowCameraProfile& profile,
                                                       const FollowCameraAccessibility& value);

    // 不正な設定は以前の値を保持する。省略された項目は既定値を使う。
    bool ParseFollowCameraProfile(NorvesLib::Core::Container::Span<const uint8_t> bytes, FollowCameraProfile& out);
} // namespace Game::Gameplay
