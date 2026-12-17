// 確認ビューアでモデルを焼き直すための入力と AssetCook の実行順を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "GameModes/AssetPreview/AssetPreviewSkinMaterialPlan.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"

#include <cstdint>

namespace Game::GameModes
{
    inline constexpr char AssetPreviewImportSettingsSuffix[] = ".import.json";

    // 読み取りに失敗したときと監視で未確定のときは、有無を判断できない。NotFound は不在と分かっている。
    struct AssetPreviewFileContent
    {
        bool bKnown = false;
        bool bExists = false;
        uint64_t Hash = 0;

        bool operator==(const AssetPreviewFileContent&) const = default;
    };

    /// 材質が参照する外部画像。色とほかの用途を兼ねる画像は色として焼く。
    struct AssetPreviewReloadImage
    {
        NorvesLib::Core::Container::String SourcePath;
        NorvesLib::Core::Container::String LogicalPath;
        bool bColor = false;
    };

    /// 元のモデルと監視対象の絶対パス、モデルとは別に焼く画像をまとめる。
    struct AssetPreviewReloadSource
    {
        NorvesLib::Core::Container::String LogicalPath;
        NorvesLib::Core::Container::String SourcePath;
        bool bSkeletal = false;
        AssetPreviewFileContent ModelContent;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> WatchPaths;
        NorvesLib::Core::Container::VariableArray<AssetPreviewReloadImage> Images;

        // 骨格つき資産だけで使う。設定の誤りは監視を続けられるように呼び出し側へ別に返す。
        NorvesLib::Core::Container::VariableArray<AssetPreviewSkinSlot> SkinSlots;
        NorvesLib::Core::Container::String BvhSettingsPath;
        AssetPreviewFileContent BvhSettingsContent;
        bool bHasBvhSettings = false;
        NorvesLib::Core::Container::String BvhSettingsError;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> BvhCookArguments;
    };

    /// AssetCook の呼び出し 1 回分。引数に実行ファイル名は含めない。
    struct AssetPreviewCookStep
    {
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> Arguments;
        NorvesLib::Core::Container::String OutputLogPath;
        NorvesLib::Core::Container::String Label;
        NorvesLib::Core::Container::String ManifestPath;
    };

    /// 変更通知の後か試行の開始時にだけ GameThread で元の glTF/GLB を読み、依存ファイルを集める。
    /// 保存途中で解析できないときも、元のファイルと取り込み設定は監視対象に残す。
    /// 骨格つき資産では BVH 設定がなくても監視し、設定に誤りがあれば BvhSettingsError に理由を残す。
    bool ResolveAssetPreviewReloadSource(const NorvesLib::Core::Container::String& logicalPath, bool bSkeletal,
                                         AssetPreviewReloadSource& out, NorvesLib::Core::Container::String& outReason);

    /// GameThread で同じビルド構成の AssetCook を探す。見つからなければ探した場所を outTried に返す。
    bool FindAssetCookExecutable(NorvesLib::Core::Container::String& outPath, NorvesLib::Core::Container::String& outTried);

    /// 試行を始めるときに GameThread でセッション専用のディレクトリを作り、絶対パスを返す。
    bool MakeAssetPreviewReloadSessionRoot(NorvesLib::Core::Container::String& outRoot);

    /// GameThread でモデル、外部画像の順に引数を組む。入力と試行先の絶対パスを受け取り、ファイルには触れない。
    /// 各段のマニフェストは後でまとめられるように別のパスを指定し、ManifestPath に残す。
    void BuildAssetPreviewCookSteps(const AssetPreviewReloadSource& source,
                                    const NorvesLib::Core::Container::String& attemptDirectory,
                                    const NorvesLib::Core::Container::String& versionedLogicalPath,
                                    NorvesLib::Core::Container::VariableArray<AssetPreviewCookStep>& outSteps);
} // namespace Game::GameModes

#endif
