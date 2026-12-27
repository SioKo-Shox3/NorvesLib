// 確認ビューアで試行ごとのマニフェストと材質の画像を読み込む関数を宣言する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Asset/CookedTextureFormat.h"
#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
} // namespace NorvesLib::Core::Asset

namespace Game::GameModes::AssetPreviewReloadTexture
{
    enum class Status : uint8_t
    {
        Missing,
        Loaded,
        Invalid
    };

    struct Rgba8Result
    {
        Status State = Status::Invalid;
        NorvesLib::Core::Asset::CookedTextureData Texture;

        /// GameThread で読み込みに成功した画像の mip 0 を参照する。画素を使う間はこの結果を保持する。
        NorvesLib::Core::Container::Span<const uint8_t> Pixels() const
        {
            return Texture.GetMipBytes(0);
        }
    };

    /// GameThread で試行専用の AssetSystem にマニフェストを読み込む。成功時は nullptr、失敗時は理由を返す。
    const char* ReadManifest(NorvesLib::Core::Asset::AssetSystem& assets,
                             const NorvesLib::Core::Container::String& manifestPath);

    /// GameThread で論理パスから NVTEX を引く。試行にない画像は Missing、解決や検証に失敗した画像は Invalid を返す。
    /// Loaded のときは Texture の幅と高さ、Pixels() の RGBA8 画素を使える。
    [[nodiscard]] Rgba8Result ReadRgba8(const NorvesLib::Core::Asset::AssetSystem& assets,
                                       const NorvesLib::Core::Container::String& logicalPath);

    /// GameThread で検証済みの RGBA8 画素を AO（R）、粗さ（G）、金属度（B）の R8 配列に分ける。
    void SplitArm(NorvesLib::Core::Container::Span<const uint8_t> pixels,
                  NorvesLib::Core::Container::VariableArray<uint8_t>& outAO,
                  NorvesLib::Core::Container::VariableArray<uint8_t>& outRoughness,
                  NorvesLib::Core::Container::VariableArray<uint8_t>& outMetallic);
} // namespace Game::GameModes::AssetPreviewReloadTexture

#endif
