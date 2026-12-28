// 焼いた散布用インポスターの読み込み口とテクスチャの所有を定義する。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Rendering/LayerImpostor.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Core::Rendering
{
    class TextureResources;

    /// 読み込みの結果。NotFound は JSON が無い（焼いていない）ことを表し、警告しない。
    enum class LayerImpostorAssetStatus : uint8_t
    {
        Loaded,
        NotFound,
        Failed
    };

    /// 呼び出し側が決める切り替えの条件。
    struct LayerImpostorAssetParams
    {
        float SwitchScreenSize = 0.0f; // この画面の大きさより小さい個体をインポスターにする
        float ShadowDistance = 0.0f;   // 影を落とすカメラからの距離の上限[m]。0 は制限なし
        bool bCastShadow = true;
    };

    /// 焼いたアトラスの記述と、4 枚のテクスチャの所有。Resources の最後の所有者が手放すと登録が解ける。
    struct LayerImpostorAsset
    {
        MegaMeshImpostorDesc Desc;
        Container::TSharedPtr<const void> Resources;
    };

    /// メッシュの論理パスの拡張子を `.impostor.json` に替えたパスを返す（拡張子が無ければ付け足す）。
    Container::AnsiString MakeLayerImpostorMetadataPath(Container::AnsiStringView meshLogicalPath);

    /// JSON はばらのファイルのルートから読み、NVTEX 4 枚はマニフェストの登録に従って読む。
    /// 開発時の既定設定では、未登録の画像だけ JSON と同じフォルダーの NVTEX から読む。
    /// CookedOnly では未登録の画像があれば失敗する。成功時に outAsset を置き換える。
    LayerImpostorAssetStatus LoadLayerImpostorAsset(const Asset::AssetSystem& assets,
                                                   Container::AnsiStringView metadataPath,
                                                   const LayerImpostorAssetParams& params,
                                                   TextureResources& textures,
                                                   LayerImpostorAsset& outAsset);
} // 名前空間 NorvesLib::Core::Rendering
