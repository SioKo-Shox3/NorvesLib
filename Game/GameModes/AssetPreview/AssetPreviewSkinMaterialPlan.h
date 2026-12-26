// 確認ビューアで骨格付き glTF の材質と画像を NVSKEL v0 のスロットに対応付ける。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Text/JsonDocument.h"

#include <cstdint>

namespace Game::GameModes
{
    /// glTF の画像の参照。外部画像のパスは再読み込み時に別途設定する。
    struct AssetPreviewSkinSlotImage
    {
        uint32_t ImageIndex = UINT32_MAX;  // images の添字。参照がなければ UINT32_MAX。
        NorvesLib::Core::Container::String SourcePath;  // 外部画像の絶対パス。
        NorvesLib::Core::Container::String LogicalPath; // 試行ごとのマニフェストに載せる論理パス。
    };

    /// NVSKEL v0 の材質スロットに対応する glTF の材質と描画用の係数、画像。
    struct AssetPreviewSkinSlot
    {
        uint32_t MaterialIndex = UINT32_MAX; // materials の添字。材質の省略時は UINT32_MAX。
        NorvesLib::Core::Container::String Name;
        float BaseColorFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        float MetallicFactor = 1.0f;
        float RoughnessFactor = 1.0f;
        AssetPreviewSkinSlotImage Albedo; // 基本色
        AssetPreviewSkinSlotImage Normal; // 法線
        AssetPreviewSkinSlotImage Arm;    // 金属度と粗さ

        bool HasImage() const
        {
            return Albedo.ImageIndex != UINT32_MAX || Normal.ImageIndex != UINT32_MAX || Arm.ImageIndex != UINT32_MAX;
        }
    };

    /// 解析済みの glTF から NVSKEL v0 の順に材質を並べる。画像のパスは空のまま返す。
    /// SkeletalGltfDecode.cpp:507-531,1088-1116 では、シーンから到達できる 1 ノードが
    /// mesh 0 と skin 0 を参照する。スロットの割り当てには唯一の meshes[0].primitives を配列順に使う。
    /// 同ファイルの 930-992 行に従い、材質番号の初出順で枠を作り、材質の省略はまとめて 1 枠にする。
    /// 同名の解消だけは材質番号順で、省略を最後に扱う（994-1075 行）。
    /// MeshCooker.cpp:4244-4252,4318-4322,4541-4561 はこの順のままスロット番号と名前を保存する。
    /// ノードや頂点の検証は焼く側に任せる。meshes か primitives が空の配列なら空の一覧を返す。
    /// 失敗時は一覧を空にし、outReason に理由を示すコードを返す。
    bool BuildAssetPreviewSkinMaterialPlan(NorvesLib::Core::JsonValue root,
                                           NorvesLib::Core::Container::VariableArray<AssetPreviewSkinSlot>& outSlots,
                                           NorvesLib::Core::Container::String& outReason);
} // namespace Game::GameModes

#endif
