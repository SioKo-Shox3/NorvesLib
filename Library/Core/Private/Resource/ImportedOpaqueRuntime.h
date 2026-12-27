#pragma once
#include "ModelMaterialStaging.h"
#include "Asset/CookedTextureFormat.h"
namespace NorvesLib::Core::ResourceIO::ModelStaging
{
    // GR79本文の既存shaderで正しく表現できるsubset。出力reasonは結果で置換する。
    [[nodiscard]] bool ValidateImportedOpaqueMaterial(const ImportedMaterialStaging& material,
                                                      Container::AnsiString& reason);

    // 静的モデルと骨格モデルで共通の画像の並び順。
    enum class ImportedTextureRole : uint8_t
    {
        Albedo = 0,
        Normal = 1,
        Arm = 2,
        Emissive = 3
    };

    // 役割に合う形式と色空間、1 層分の全ミップを検査する。不透明な基本色のアルファは RGBA8 で検査する。
    [[nodiscard]] bool ValidateImportedTexture(const Asset::CookedTextureData& texture,
                                               ImportedTextureRole role, bool bRequireOpaqueAlpha,
                                               Container::AnsiString& reason);
    struct ImportedArmMip
    {
        uint32_t Width = 0, Height = 0;
        Container::VariableArray<uint8_t> Pixels[3];
    };
    struct ImportedArmChannels
    {
        Container::VariableArray<ImportedArmMip> Mips;
    };
    // RGBA8 の全ミップから指定成分を分ける。マスクが 0 なら空の結果を返し、失敗時は out を保つ。
    [[nodiscard]] bool SplitImportedArmChannels(const Asset::CookedTextureData& texture, uint8_t mask,
                                                ImportedArmChannels& out, Container::AnsiString& reason);
} // namespace NorvesLib::Core::ResourceIO::ModelStaging
