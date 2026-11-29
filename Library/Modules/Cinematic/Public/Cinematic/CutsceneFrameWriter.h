// カットシーンの評価結果をゲーム側へ反映し、演出用のカメラショットを管理する。
#pragma once

#include "Cinematic/CinematicTypes.h"

namespace NorvesLib::Modules::Cinematic
{
    class ActorBinding;
    class ICutsceneHost;
    struct EvaluatedFrame;
    struct Timeline;

    /// 評価の結果を host へ書き、カットシーンが持つ Director のショットを 1 本管理する。GameThread 専用。
    class CutsceneFrameWriter
    {
    public:
        CutsceneFrameWriter() = default;
        CutsceneFrameWriter(const CutsceneFrameWriter&) = delete;
        CutsceneFrameWriter& operator=(const CutsceneFrameWriter&) = delete;

        /// ショットを持っていなければ、現在のカメラを fadeIn の指定で黒へ暗転させる。
        void BeginPreparingFade(ICutsceneHost& host, const BlendSpec& fadeIn);
        /// 評価結果を書く。再生開始・シーク・分岐で時刻が飛ぶときは bDiscontinuity でカットを指定する。
        void Write(ICutsceneHost& host, const Timeline& timeline, const EvaluatedFrame& frame, const ActorBinding& actors,
                   bool bDiscontinuity);
        /// ショットを持っていれば blendOut の指定で手放す。
        void ReleaseCamera(ICutsceneHost& host, const BlendSpec& blendOut);
        [[nodiscard]] bool HasCameraShot() const { return m_Shot.IsValid(); }
        /// host を呼ばずに状態を捨てる。
        void Reset();

    private:
        ShotHandle m_Shot;
        BlendSpec m_PreparingFade;
        bool m_bPreparingFade = false;
        int32_t m_LastTrackIndex = -1;
        int32_t m_LastShotIndex = -1;
    };
} // namespace NorvesLib::Modules::Cinematic
