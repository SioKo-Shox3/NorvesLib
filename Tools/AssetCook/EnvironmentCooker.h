// 正距円筒の環境マップから原画、拡散照度、鏡面のプリフィルタを生成する。
#pragma once

#include "Rendering/IblGeneration.h"
#include "TextureCooker.h"

namespace NorvesLib::Tools::AssetCook
{
    struct EnvironmentCookResult
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        TextureCookResult Radiance;
        TextureCookResult Diffuse;
        TextureCookResult Prefilter;

        // 書き出した各段と照合するため、計算結果のうち派生画像の画素だけを残す。
        Core::Container::VariableArray<uint16_t> DiffuseHalf;
        Core::Container::VariableArray<uint16_t> PrefilterHalf[Core::Rendering::IblPrefilterMipCount];
    };

    [[nodiscard]] bool CookEnvironment(ByteArray bytes, const Core::Container::AnsiString& sourceName,
                                       float luminanceScaleNits, BlockQuality quality,
                                       EnvironmentCookResult& out, ErrorString& error);
}
