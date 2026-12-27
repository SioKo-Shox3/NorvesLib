// カットシーンの連番出力に使う画素変換と、撮影条件・フレームごとの記録の書き出しを宣言する。
#pragma once

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct CapturedFrame;
}

namespace Game::Cutscene
{
    /// 撮影した半精度または単精度の RGBA から行末の余白を除き、幅×高さ×4 個の線形 float 値に変換する。
    /// 撮影の失敗や形式・寸法・データ量の不整合は false を返す。非有限値は 0 に置き換え、
    /// outNonFiniteComponents が指定されていれば、置き換えた成分数を返す。
    bool DecodeCapturedLinearRgba(const NorvesLib::Core::Rendering::CapturedFrame& frame,
                                  NorvesLib::Core::Container::VariableArray<float>& outPixels,
                                  size_t* outNonFiniteComponents = nullptr);

    /// --render-cutscene は従来のファイル名と記録形式を使う。
    enum class CutsceneSequenceMode : uint8_t
    {
        Legacy,
        PathTracing,
        Raster
    };

    struct CutsceneSequenceManifest
    {
        CutsceneSequenceMode Mode = CutsceneSequenceMode::Legacy;
        NorvesLib::Core::Container::String OutputDirectory; // 既存の出力先ディレクトリ
        NorvesLib::Core::Container::String SceneName;
        NorvesLib::Core::Container::String CutsceneId;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t SamplesPerPixel = 0;
        uint32_t SamplesPerFrame = 1;
        uint32_t Seed = 0;
        uint32_t RasterSamples = 0;
        uint32_t StepsPerFrame = 0;
        uint32_t FrameRate = 0;
        NorvesLib::Core::Container::String Shutter;
        NorvesLib::Core::Container::String Aperture;
        NorvesLib::Core::Container::String FocusDistance;
        int64_t TicksPerFrame = 0;
        int64_t FirstFrame = 0;
        int64_t LastFrame = -1;
        NorvesLib::Core::Container::VariableArray<int64_t> CutFrames; // 出力範囲内のカットの境界を昇順に並べる

        [[nodiscard]] const NorvesLib::Core::Container::String& GetOutputName() const
        {
            return Mode == CutsceneSequenceMode::Legacy ? SceneName : CutsceneId;
        }
    };

    /// 最初の画像を保存する直前に、予定範囲の撮影条件を一時ファイルから置き換える。
    /// 成功時に outPath に <出力名>_manifest_frames<開始番号>-<終了番号>.txt のパスを返す。
    bool WriteCutsceneSequenceManifest(const CutsceneSequenceManifest& manifest,
                                       NorvesLib::Core::Container::String* outPath = nullptr);

    /// <出力名>_frames.txt にフレーム番号と実際の累積試料数を 1 行追記する。ファイルがなければ作る。
    bool AppendCutsceneSequenceFrameLog(const NorvesLib::Core::Container::String& outputDirectory,
                                        const NorvesLib::Core::Container::String& outputName, int64_t frame, uint32_t samples);
} // namespace Game::Cutscene
