#pragma once

#include "Asset/CookedMeshSequenceFormat.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct MeshSequenceFrameFile
    {
        uint32_t Number = 0;        // 元のファイルの番号
        std::filesystem::path Path; // 空のフレームも含め、frames.pattern と番号から決めたパス
        bool bEmpty = false;        // 記述で空と指定したフレーム
    };

    struct MeshSequenceSpec
    {
        // 入力の規模に応じて見直す仮の既定値。
        static constexpr uint32_t DefaultMaxFrameVertices = 1000000;
        static constexpr uint32_t DefaultMaxFrameTriangles = 2000000;
        static constexpr uint64_t DefaultMaxFrameInputBytes = 1ull << 30;
        static constexpr uint64_t DefaultMaxOutputBytes = 2ull << 30;

        Core::Container::VariableArray<MeshSequenceFrameFile> Frames; // 空のフレームを含む番号の昇順
        uint32_t FpsNumerator = 30;
        uint32_t FpsDenominator = 1;
        Core::Asset::CookedMeshSequenceMaterial Material = Core::Asset::CookedMeshSequenceMaterial::Opaque;
        Core::Container::AnsiString VelocityAttribute = "_VELOCITY";
        double VelocityScale = 1.0;
        uint32_t MaxFrameVertices = DefaultMaxFrameVertices;
        uint32_t MaxFrameTriangles = DefaultMaxFrameTriangles;
        uint64_t MaxFrameInputBytes = DefaultMaxFrameInputBytes;
        uint64_t MaxOutputBytes = DefaultMaxOutputBytes;
        Core::Container::VariableArray<uint8_t> SourceBytes; // ハッシュに使う、BOM を含む元の JSON の全バイト
    };

    namespace MeshSequenceDetail
    {
        Core::Container::AnsiString Decimal(uint64_t value, size_t width = 0);

        // 昇順の番号を連続する範囲にまとめる。省略分は番号の件数で示す。
        void AppendRanges(Core::Container::AnsiString& text, const char* message,
                          const Core::Container::VariableArray<uint32_t>& numbers);
    } // namespace MeshSequenceDetail

    /// 記述を読み、各番号のファイルの状態を確認する。成功時だけ out を置き換える。
    [[nodiscard]] bool LoadMeshSequenceSpec(const std::filesystem::path& path, MeshSequenceSpec& out,
                                            Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
