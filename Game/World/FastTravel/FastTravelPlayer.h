// 有効なカメラが追う対象からファストトラベルで動かすプレイヤーを求める。
#pragma once

namespace NorvesLib::Core
{
    class Entity;
    class World;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Component
{
    class CameraComponent;
    class SpringArmComponent;
} // namespace NorvesLib::Core::Component

namespace Game::FastTravel
{
    // ポインタは取得したフレーム内だけで使う。次のフレームでは Entity とコンポーネントの ID から引き直す。
    struct FastTravelPlayer
    {
        NorvesLib::Core::Entity* Root = nullptr; // プレイヤーの位置を持つ、親のない Entity。
        NorvesLib::Core::Component::SpringArmComponent* Arm = nullptr; // 対象を追うカメラの腕。
        NorvesLib::Core::Component::CameraComponent* Camera = nullptr; // 腕と組にして選んだ描画用のカメラ。

        // 腕の追従対象から親をたどる。対象がなければ nullptr を返す。
        static NorvesLib::Core::Entity* ResolveRoot(const NorvesLib::Core::Component::SpringArmComponent& arm);

        bool IsValid() const { return Root != nullptr; }
    };

    // GameThread 専用。有効なカメラと同じ Entity の腕を選び、追従対象の根と一緒に返す。
    // 腕と持ち主は更新中のものに限る。祖先は有効で破棄待ちでなければ、更新が止まっていてもよい。
    // FollowCameraComponent を優先し、次に描画順が小さいものを選ぶ。同順なら根から深さ優先で先に見つけた腕を使う。
    // requiredRoot を指定すると、その根を追う腕に限る。候補がなければ無効な値を返す。
    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world,
                                          const NorvesLib::Core::Entity* requiredRoot = nullptr);
} // namespace Game::FastTravel
