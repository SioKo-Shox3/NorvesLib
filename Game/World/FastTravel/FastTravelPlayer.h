// 追従カメラの対象からファストトラベルで動かすプレイヤーを求める。
#pragma once

namespace NorvesLib::Core
{
    class Entity;
    class World;
}

namespace NorvesLib::Core::Component
{
    class SpringArmComponent;
}

namespace Game::FastTravel
{
    // ポインタは取得したフレーム内だけで使う。次のフレームでも使う場合は ObjectId を保存して引き直す。
    struct FastTravelPlayer
    {
        NorvesLib::Core::Entity* Root = nullptr; // プレイヤーの位置を持つ、親のない Entity。
        NorvesLib::Core::Component::SpringArmComponent* Arm = nullptr; // 対象を追うカメラの腕。

        bool IsValid() const { return Root != nullptr; }
    };

    // GameThread 専用。根から深さ優先で、有効な対象を持つ最初の腕を探す。見つからなければ無効な値を返す。
    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world);
} // namespace Game::FastTravel
