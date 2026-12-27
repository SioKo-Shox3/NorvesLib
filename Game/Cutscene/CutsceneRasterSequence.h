// ラスタの連番出力で、助走から各刻みの再生、撮影、平均画像の保存までを進める。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Cinematic/RasterAccumulationPlan.h"

namespace NorvesLib::Modules::Cinematic
{
    class CameraDirector;
    class CutscenePlayer;
}

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace Game::Cutscene
{
    class CutsceneSequenceDriver;

    class CutsceneRasterSequence
    {
    public:
        void DrivePlayer(CutsceneSequenceDriver& driver, NorvesLib::Modules::Cinematic::CutscenePlayer& player,
                         NorvesLib::Modules::Cinematic::CameraDirector& director);
        void OnPreRender(CutsceneSequenceDriver& driver, NorvesLib::Core::Rendering::RenderWorld& renderWorld);
        void OnPostRender(CutsceneSequenceDriver& driver, NorvesLib::Core::Rendering::RenderWorld& renderWorld);

    private:
        void ReadSample(CutsceneSequenceDriver& driver, NorvesLib::Core::Rendering::RenderWorld& renderWorld);
        void SaveFrame(CutsceneSequenceDriver& driver);

        NorvesLib::Modules::Cinematic::RasterFrameAccumulator m_Accumulator;
        NorvesLib::Core::Container::VariableArray<float> m_Pixels;
        NorvesLib::Modules::Cinematic::RasterSampleJitter m_Jitter;
        int64_t m_PreparationDeadlineTicks = 0;
        uint64_t m_SequenceFrame = 0;
        uint64_t m_RenderFrame = 0;
        uint64_t m_RequestFrame = 0;
        uint32_t m_Step = 0; // 助走中は 0。出力中はフレームごとに 1 から N まで進む。
        bool m_bStepReady = false;
        bool m_bCaptureStep = false;
        bool m_bReplayOnly = false;
    };
} // namespace Game::Cutscene
#endif
