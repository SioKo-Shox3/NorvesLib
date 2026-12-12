// カットシーンの終了時にアクターのどの状態を戻すかを決める。
#include "Cinematic/ICutsceneHost.h"

namespace NorvesLib::Modules::Cinematic
{
    CutsceneRestoreMask GetCutsceneRestoreMask(TimelineActorOnEnd onEnd)
    {
        using Mask = CutsceneRestoreMask;
        switch (onEnd)
        {
        case TimelineActorOnEnd::Keep:
            return Mask::Body | Mask::Components | Mask::AnimationPlayback;
        case TimelineActorOnEnd::Restore:
            return Mask::All;
        case TimelineActorOnEnd::Hide:
            return Mask::All & ~Mask::Visibility;
        case TimelineActorOnEnd::Destroy:
            return Mask::None;
        default:
            return Mask::All;
        }
    }
} // namespace NorvesLib::Modules::Cinematic
