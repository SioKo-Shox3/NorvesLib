// カットシーンのポスト処理をカメラのショットに反映する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"

namespace NorvesLib::Core::Rendering
{
    struct PostProcessProfile;
}

namespace NorvesLib::Modules::Cinematic
{
    struct CameraShotState;
    struct EvaluatedPost;
    struct Timeline;
}

namespace Game::Cutscene
{
    /// GameThread 専用。ホストごとにそのフレームのポスト処理を保持する。
    /// カメラのショットがないフレームでは、適用先のレイヤーがないためポストトラックは効かない。
    class CutscenePost
    {
    public:
        /// 毎フレーム、評価した露出補正とプロファイル名を受け取る。
        void Update(const NorvesLib::Modules::Cinematic::Timeline& timeline,
                    const NorvesLib::Modules::Cinematic::EvaluatedPost& post);
        /// PushShot・UpdateShot の直前に、補正前のショットに一度だけ適用する。
        void Decorate(NorvesLib::Modules::Cinematic::CameraShotState& inOutState);
        /// カットシーンの終了時に設定と警告の履歴を消す。
        void Reset();

    private:
        bool TryResolveProfile(NorvesLib::Core::Rendering::PostProcessProfile& outProfile);

        bool m_bHasExposureCompensation = false;
        float m_ExposureCompensation = 0.0f;
        NorvesLib::Core::Container::AnsiString m_ProfileName;
#if NORVES_ENABLE_LOGGING
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::AnsiString> m_WarnedProfiles;
#endif
    };
}
