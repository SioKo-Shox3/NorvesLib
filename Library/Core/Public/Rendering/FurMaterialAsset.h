// ファー材質の読み込み、編集、保存を GameThread から行う。
#pragma once

#include "Asset/CookedFurMaterialFormat.h"
#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#include "Rendering/RenderResourcesFwd.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Core::Rendering
{
    enum class FurMaterialAssetState : uint8_t
    {
        Empty,
        Loading,
        Ready,
        Failed
    };

    // GameThread 専用。RenderResources は借りるため、使う側がその破棄前に Reset する。
    class FurMaterialAsset
    {
    public:
        FurMaterialAsset();
        ~FurMaterialAsset();
        FurMaterialAsset(const FurMaterialAsset&) = delete;
        FurMaterialAsset& operator=(const FurMaterialAsset&) = delete;

        // 読み込みを受け付けたら true。同期的に失敗した場合は false を返す。
        // 参照したマップを 1 枚でも読めない場合や、albedo 以外のマップが sRGB の場合は Failed になる。
        // その場合は材質を作成せず、既存の材質も変更しない。
        // 同じ RenderResources で再読み込みに成功すると、同じ材質を更新する。
        bool Load(RenderResources& resources, const Container::TSharedPtr<const Asset::AssetSystem>& assets,
                  Container::AnsiStringView logicalPath);
        // 材質を解放し、後から届くテクスチャの読み込み結果を無視する。
        void Reset();

        [[nodiscard]] FurMaterialAssetState GetState() const;
        [[nodiscard]] const Container::AnsiString& GetError() const;
        [[nodiscard]] const Container::AnsiString& GetLogicalPath() const;
        [[nodiscard]] MaterialHandle GetMaterial() const; // Ready になるまで無効。
        [[nodiscard]] const Asset::FurMaterialDesc& GetDesc() const;
        [[nodiscard]] uint64_t GetRevision() const; // 材質が未登録なら 0。

        // Ready のときだけ編集できる。検査か更新に失敗したら以前の値を保つ。
        [[nodiscard]] bool SetValues(const FurParams& params, const FurRegion* regions, uint32_t regionCount);
#if NORVES_BUILD_DEVELOPMENT
        // 元の JSON の絶対パスを返す。読み込み前や保存先を特定できない場合は空にする。
        [[nodiscard]] Container::AnsiString GetSourceJsonPath() const;
        // テクスチャを保ち、元の JSON から数値だけを読み直す。殻数を固定中は距離ごとの段も保つ。
        [[nodiscard]] bool ReloadJsonValues(bool bKeepShellLevels = false);
#endif
        // 開発ビルドで元の .furmat.json に保存し、成功時に保存先のパスを返す。
        [[nodiscard]] bool SaveJson(Container::AnsiString& outPath, Container::AnsiString& outError) const;

    private:
        struct SharedState;
        Container::TSharedPtr<SharedState> m_State;
    };
} // namespace NorvesLib::Core::Rendering
