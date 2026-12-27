// カットシーンの連番出力の起動引数と、再生・撮影・保存の進行を管理する。
#pragma once

#include "Cutscene/CutsceneSequenceOutput.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Debug/DebugConfig.h"
#include <cstdint>

#if NORVES_BUILD_DEVELOPMENT
#include "Cinematic/CutsceneSequencePlan.h"
#include "Cutscene/CutsceneRasterSequence.h"
#include "Debug/CaptureSettle.h"
#endif

namespace NorvesLib::Modules::Cinematic
{
    class CutscenePlayer;
}

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
    struct CapturedFrame;
}

namespace Game::Cutscene
{
    struct CutsceneSequenceTiming
    {
        int64_t FixedDeltaNumeratorNanoseconds = 0;
        int64_t FixedDeltaDenominator = 1;
        double FrameDurationNumerator = 0.0;
        double FrameDurationDenominator = 1.0;
        int64_t RasterShutterNumerator = 1;
        int64_t RasterShutterDenominator = 1;
    };

    struct CutsceneSequenceOptions
    {
        CutsceneSequenceMode Mode = CutsceneSequenceMode::Legacy;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t RasterSamples = 16;
        bool bKeepExistingFrames = false;
        NorvesLib::Core::Container::String SceneName;
        NorvesLib::Core::Container::String CutsceneId;
        NorvesLib::Core::Container::String OutputDirectory;
        bool bHasFrameRange = false;
        int64_t FirstFrame = 0;
        int64_t LastFrame = 0;
        uint32_t SamplesPerPixel = 64;
        uint32_t SamplesPerFrame = 1;
        uint32_t Seed = 0;
        NorvesLib::Core::Container::String Shutter;
        NorvesLib::Core::Container::String Aperture;
        NorvesLib::Core::Container::String FocusDistance;
        CutsceneSequenceTiming Timing;
    };

    enum class CutsceneSequenceArgumentResult : uint8_t { NotRequested, Requested, Invalid };

    /// 起動引数から連番の書き出しの指定を読む。Invalid のときは outError に理由を返す。
    CutsceneSequenceArgumentResult ParseCutsceneSequenceArguments(
        const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& args,
        CutsceneSequenceOptions& outOptions, NorvesLib::Core::Container::String& outError);

    /// GameCutsceneBridge が所有し、ゲームスレッドでのみ使う。
    class CutsceneSequenceDriver
    {
    public:
        void Configure(const CutsceneSequenceOptions& options);
        /// 準備に失敗したときや再生が予定より早く終わったときに、進行中の書き出しを中止する。
        void Abort(const char* reason, const char* message);
        [[nodiscard]] bool IsEnabled() const;
        [[nodiscard]] bool HasFailed() const;

        /// CutsceneMode の DrivePlayer から毎フレーム呼び、準備と再生を進める。
        void DrivePlayer(NorvesLib::Modules::Cinematic::CutscenePlayer& player, float deltaTime);
        /// 描画前に読み込みの状態を確認し、ラスタの試料を撮る刻みでは撮影を要求する。
        void OnPreRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld);
        /// 描画後に撮影結果を受け取り、保存と終了の判定を行う。
        void OnPostRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld);

#if NORVES_BUILD_DEVELOPMENT
    private:
        friend class CutsceneRasterSequence;
        enum class Phase : uint8_t { Disabled, Start, Preparing, Settling, Raster, Preroll, Advance, Capturing, Done, Failed };

        void Start(const NorvesLib::Modules::Cinematic::CutscenePlayer& player);
        void RequestCapture(NorvesLib::Core::Rendering::RenderWorld& renderWorld, uint32_t minimumSamples);
        bool WriteFrame(const NorvesLib::Core::Rendering::CapturedFrame& frame);
        bool SaveFrame(const NorvesLib::Core::Container::VariableArray<float>& pixels, uint32_t samples);
        void Fail(const char* reason, const char* message);

        Phase m_Phase = Phase::Disabled;
        NorvesLib::Modules::Cinematic::CutsceneSequencePlan m_Plan;
        NorvesLib::Modules::Cinematic::RasterAccumulationPlan m_RasterPlan;
        CutsceneRasterSequence m_Raster;
        CutsceneSequenceManifest m_Manifest;
        CutsceneSequenceTiming m_Timing;
        Debug::CaptureSettle m_Settle;
        bool m_bHasFrameRange = false;
        bool m_bKeepExistingFrames = false;
        bool m_bManifestSaved = false;
        bool m_bSettled = false;
        float m_FrameDuration = 0.0f;
        int64_t m_Frame = 0;
        uint64_t m_StampRenderedFrame = 0;
        uint64_t m_RequestId = 0;
        uint32_t m_PreviousCutSerial = 0;
#endif
    };
} // namespace Game::Cutscene
