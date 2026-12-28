// 解凍済みlinear RGBA8からARMの判定と焼込を行う。画像IO・RHI・ファイル出力は含まない。
#pragma once
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Resource/MaterialImportPolicy.h"
#include <cstddef>
#include <cstdint>
namespace NorvesLib::Tools::AssetCook
{
    struct ArmImageView
    {
        bool Present = false;
        uint32_t Width = 0, Height = 0;
        Core::Container::Span<const uint8_t> Pixels;
    };
    // glTF の AO と metallicRoughness を係数を掛けずに ORM へ詰める。
    // 両入力は存在する密な RGBA8 とし、失敗時は出力を変更しない。
    [[nodiscard]] bool PackGltfOrmRgba8(const ArmImageView& occlusion, const ArmImageView& metallicRoughness,
        Core::Container::VariableArray<uint8_t>& outPixels, uint32_t& outWidth, uint32_t& outHeight,
        Core::Container::AnsiString& error);
    struct ArmImageInputs
    {
        ArmImageView Occlusion;
        ArmImageView MetallicRoughness;
    };
    struct ArmImagePlan
    {
        Core::AssetImport::ArmChannelDecision Channels[3];
        bool HasSourceImage[3]{};
        uint8_t TextureMask = 0; // bit0 AO、bit1 roughness、bit2 metallic
        uint32_t Width = 0, Height = 0;
        size_t ByteCount = 0; // 全channelが定数なら0で、ARM画像を生成しない。
    };
    enum class ArmImageStatus : uint8_t
    {
        Success, InvalidImage, InvalidPolicy, OutputLimit, InvalidOutput, OverlappingStorage
    };
    // Present が真なら、画像は隙間なく並んだ Width × Height × 4 バイトの RGBA8 とする。
    // 画像がなければ glTF の既定値である白を使い、元画像がある場合と区別する。
    // factors は順に AO の強さ、粗さの係数、金属度の係数。呼び出し中は入力を変更しない。
    // 元画像のヒストグラムで判定し、テクスチャとして残る画像の最大の幅と高さを出力に使う。
    // 出力のバイト数が上限を超えた場合は OutputLimit を返し、out は変更しない。
    [[nodiscard]] ArmImageStatus AnalyzeArmImages(const ArmImageInputs& images,
        const Core::AssetImport::ArmImportPolicy& policy, const double (&factors)[3], ArmImagePlan& out) noexcept;
    // 入力、pixels、out の領域は互いに重ねない。再解析と検証を終えてから書き込む。
    // 失敗時は pixels と out を変更しない。成功時も pixels の余った末尾は変更しない。
    // 出力画素の中心に最も近い元画素を選ぶ。アルファは金属度・粗さの画像から取り、
    // その画像を使わない場合は AO の画像から取る。
    [[nodiscard]] ArmImageStatus BakeArmImages(const ArmImageInputs& images,
        const Core::AssetImport::ArmImportPolicy& policy, const double (&factors)[3],
        Core::Container::Span<uint8_t> pixels, ArmImagePlan& out) noexcept;
} // namespace NorvesLib::Tools::AssetCook
