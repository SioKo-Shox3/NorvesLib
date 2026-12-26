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
    // ポインタは取得したフレーム内だけで使う。次のフレームでも使う場合は ObjectId を保存して引き直す。
    struct FastTravelPlayer
    {
        NorvesLib::Core::Entity* Root = nullptr; // プレイヤーの位置を持つ、親のない Entity。
        NorvesLib::Core::Component::SpringArmComponent* Arm = nullptr; // 対象を追うカメラの腕。
        NorvesLib::Core::Component::CameraComponent* Camera = nullptr; // 腕と組にして選んだ描画用のカメラ。

        bool IsValid() const { return Root != nullptr; }
    };

    // GameThread 専用。有効なカメラと同じ Entity の腕を選び、追従対象の根と一緒に返す。
    // 腕と持ち主は更新中のものに限る。祖先は有効で破棄待ちでなければ、更新が止まっていてもよい。
    // FollowCameraComponent を優先し、次に描画順が小さいものを選ぶ。同順なら根から深さ優先で先に見つけた腕を使う。
    // 追従対象を持つ候補がなければ無効な値を返す。
    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world);
} // namespace Game::FastTravel
