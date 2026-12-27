#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /** @brief GameThread がまとめ、FramePacket で RenderThread に渡すシェーダーの再読み込み要求。 */
    struct ShaderReloadRequest
    {
        uint64_t Serial = 0; // 0 は要求なし
        bool bAllShaders = false;
        Container::VariableArray<Container::String> ChangedFiles; // 変更されたファイルのフルパス
    };

    /** @brief 再読み込みに失敗したファイル名とエラー文。RenderThread が結果に記録し、GameThread が読み取る。 */
    struct ShaderReloadFailureInfo
    {
        Container::String Filename;
        Container::String ErrorMessage;
    };

    /** @brief RenderThread が処理を終えて公開し、GameThread が値で受け取る直近の再読み込み結果。 */
    struct ShaderReloadReport
    {
        uint64_t Serial = 0; // 要求と同じ番号。0 はまだ結果なし
        uint64_t Generation = 0;
        uint32_t ChangedCount = 0; // 変更ファイル数。全件指定では再コンパイルを試みた数
        uint32_t RebuiltCount = 0;
        uint32_t FailedCount = 0;
        Container::VariableArray<ShaderReloadFailureInfo> Failures;
        Container::VariableArray<Container::String> RestartRequiredPasses;
    };
}
