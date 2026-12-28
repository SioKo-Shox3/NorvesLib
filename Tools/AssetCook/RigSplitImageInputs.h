#pragma once
// 骨格モデルの材質画像を読み込み、展開し、書き出すときの上限。
#include "MeshCooker.h"
#include "TextureCooker.h"
#include "Resource/RigGltfImportCapture.h"
namespace NorvesLib::Tools::AssetCook
{
    struct RigSplitImageLimits
    {
        // 入力は読み込み前に 1 枚の大きさとモデル全体の残量を確認し、画像番号ごとに 1 回数える。
        uint64_t MaxEncodedBytes = 32ull * 1024 * 1024;
        uint64_t MaxTotalEncodedBytes = 128ull * 1024 * 1024;
        // 確保前に RGBA8 の大きさを確認する。モデル全体では元画像の展開分と派生画像の保存分を数える。
        uint64_t MaxDecodedBytes = 64ull * 1024 * 1024;
        uint64_t MaxTotalDecodedBytes = 1024ull * 1024 * 1024;
        // 1 回の展開中にデコーダーが同時に使える作業領域。
        uint64_t MaxDecoderWorkspaceBytes = 256ull * 1024 * 1024;
        // 全材質の出力をまとめた後、NVTEX のヘッダー・表・全ミップを 1 件ごとに数える。
        uint64_t MaxOutputBytes = 128ull * 1024 * 1024;
        uint64_t MaxTotalOutputBytes = 512ull * 1024 * 1024;
        // 元画像と派生画像の各辺、入力の画像一覧の件数を制限する。
        uint32_t MaxDimension = 4096;
        uint32_t MaxSourceImages = 256;
    };
    [[nodiscard]] bool IsValidRigSplitImageLimits(const RigSplitImageLimits&) noexcept;
    [[nodiscard]] bool DecodeRigSplitImage(Core::Container::Span<const uint8_t>, const RigSplitImageLimits&,
                                           DecodedTextureRgba8& out, Core::Container::AnsiString& error);
    struct RigSplitImageEntry
    {
        uint32_t Index = 0;
        std::filesystem::path CanonicalFile;
        MeshEmbeddedImage Encoded;
        DecodedTextureRgba8 Decoded;
        Core::Gltf::DataUriMime Mime = Core::Gltf::DataUriMime::Unknown;
    };
    struct RigSplitImageInputs
    {
        const Core::Skeletal::RigGltfImportCapture* Capture = nullptr;
        std::filesystem::path SourcePath;
        RigSplitImageLimits Limits;
        Core::Container::VariableArray<RigSplitImageEntry> Entries;
        uint64_t EncodedBytes = 0, DecodedBytes = 0, OutputBytes = 0;
        // 材質ごとに、読み出した圧縮データと展開画素のコピー、派生画像の作業用画素を確保前に数える。
        // 上限は MaxTotalEncodedBytes と MaxTotalDecodedBytes の合計。保存分の集計は次の材質にも引き継ぐ。
        uint64_t ReturnedCopyBytes = 0;
        void BeginMaterial() noexcept { ReturnedCopyBytes = 0; }
        [[nodiscard]] bool Read(uint32_t index, MeshEmbeddedImage&, DecodedTextureRgba8&, Core::Gltf::DataUriMime&,
                                Core::Container::AnsiString&);
        [[nodiscard]] bool ReserveCopies(uint64_t bytes, Core::Container::AnsiString&);
        [[nodiscard]] bool ReserveDerived(uint64_t bytes, uint32_t width, uint32_t height,
                                          Core::Container::AnsiString&);
        [[nodiscard]] bool ReserveOutput(uint64_t bytes, Core::Container::AnsiString&);
    };
} // namespace NorvesLib::Tools::AssetCook
