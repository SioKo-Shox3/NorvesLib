// 姿勢ごとのクリップ名と、クリップがないときの代替姿勢を扱う。
#pragma once

#include "AI/Behavior/BehaviorTypes.h"

namespace NorvesLib::Core
{
    class JsonValue;
}

namespace NorvesLib::Modules::AI
{
    class StanceToClipTable
    {
    public:
        Core::Identity Machine;      ///< 姿勢を切り替える状態機械の名前。空なら遷移を要求しない。
        float BlendSeconds = 0.25f;  ///< 姿勢を切り替えるときの補間時間（秒）。

        /// 姿勢にクリップを割り当てる。空の名前を渡すと割り当てを解除する。
        void SetClip(EAnimalStance stance, Core::Identity clip);

        /// 使用できる最も近い姿勢とクリップを返す。候補がなければ要求した姿勢を返し、outClip を空にする。
        EAnimalStance Resolve(EAnimalStance requested, Core::Identity& outClip) const;

    private:
        Core::Identity m_Clips[kAnimalStanceCount];
    };

    /// 姿勢の設定を読み込む。失敗時は out を変更せず、該当箇所と理由を error に書く。
    bool ParseStancesJson(const Core::JsonValue& stances, const Core::Container::String& path,
                          StanceToClipTable& out, Core::Container::String& error);
} // namespace NorvesLib::Modules::AI
