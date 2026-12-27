// 連番画像と HDR の画面を線形 RGB の EXR で保存する。
#pragma once

#include "Container/String.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct CapturedFrame;

    /// blit 後の BackBuffer を scRGB または HDR10 で撮影したか。中間画像なら false。
    bool IsHdrPresentationCapture(const CapturedFrame& frame);

    /// ファイル名の末尾の拡張子を .exr に替える。拡張子がなければ .exr を付ける。
    Container::String MakeHdrCapturePath(const Container::String& path);

    /// HDR の BackBuffer を線形 Rec.709（1.0 = 80 nit）の RGB で指定のパスに保存する。
    /// HDR の画面を撮影した結果でない場合や画素の並びが不正な場合は false を返す。
    bool WriteCapturedFrameExr(const CapturedFrame& frame, const Container::String& path);

    // 出力先ディレクトリは既存とする。成功時だけ完成ファイルを公開する。
    bool WritePathTracingExrFrame(const char* outputDirectory,
                                  const char* sceneName,
                                  uint32_t seed,
                                  uint32_t samplesPerPixel,
                                  uint32_t frameIndex,
                                  uint32_t width,
                                  uint32_t height,
                                  const float* linearRgbaPixels,
                                  size_t floatCount,
                                  Container::String* writtenPath = nullptr);

    /// 連番画像の保存先を返す。出力先が空か連番の名前が不正なら空文字列を返す。
    Container::String MakeSequenceExrFramePath(const char* outputDirectory, const char* sequenceName, uint32_t frameIndex);

    /// 既存のフォルダに <sequenceName>_frame%06u.exr の形式で連番画像を保存する。
    /// 名前には半角英数字と「_」「-」を使える。成功時だけ writtenPath に保存先を返す。
    bool WriteSequenceExrFrame(const char* outputDirectory,
                               const char* sequenceName,
                               uint32_t frameIndex,
                               uint32_t width,
                               uint32_t height,
                               const float* linearRgbaPixels,
                               size_t floatCount,
                               Container::String* writtenPath = nullptr);
}
