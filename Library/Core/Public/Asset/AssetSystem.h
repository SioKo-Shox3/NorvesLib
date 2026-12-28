#pragma once

#include "Asset/AssetFileReader.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetResolveResult.h"
#include "Container/String.h"
#include "Container/StringView.h"

namespace NorvesLib::Core::Asset
{
    class AssetPackageStore;

    enum class AssetPackageReadMode : uint8_t
    {
        Indexed,
        WholeFile
    };

    /**
     * @brief 論理パスをクック済みのエントリまたはばらのファイルへ解決する。
     *
     * テクスチャ・モデル・音声の読み込みは GEngine の設定に従う。
     * CookedOnly ではクック済みのデータがなくても、ばらのファイルを開かない。
     *
     * スレッド契約:
     * - マニフェストと設定を変更していなければ、解決と読み込みは複数スレッドから呼べる。
     * - 解決中のマニフェストや設定の変更はサポートしない。
     * - GPU 資源は作らず、同期された索引キャッシュを持つ。ファイルの大きさ・更新時刻が
     *   変わった場合とマニフェストの差し替え時に無効化する。
     * - TextureAssetResolver のスナップショットごとに作り直され、世代を越えて保持しない。
     */
    class AssetSystem
    {
    public:
        AssetSystem();
        explicit AssetSystem(const Container::AnsiString &assetRoot);

        // マニフェストにないテクスチャ等をばらのファイルとして読むときの root を、クック済みの root と別にする。
        // 空なら従来どおりクック済みの root と同じ場所を読む。
        void SetLooseAssetRoot(const Container::AnsiString &looseAssetRoot);
        [[nodiscard]] const Container::AnsiString &GetLooseAssetRoot() const noexcept;

        // クック済みの sRGB 指定のテクスチャを、sRGB の復号なしの UNORM としてアップロードさせる。
        // 今のシェーダーは色のテクスチャ（アルベド）を標本のまま使い、ばらの PNG・JPG も UNORM で上げているため、
        // クック済みの色をばらと同じ見た目で描くための互換設定（既定は無効で、クック済みの指定のとおり sRGB で上げる）。
        void SetTreatSrgbTexturesAsLinear(bool bTreatAsLinear) noexcept { m_bTreatSrgbTexturesAsLinear = bTreatAsLinear; }
        [[nodiscard]] bool GetTreatSrgbTexturesAsLinear() const noexcept { return m_bTreatSrgbTexturesAsLinear; }

        // クック済みを使う前提の設定で、マニフェスト自体を読めなかったことを示す。立てておくと、マニフェストが無いために
        // ばらのファイルで読んだテクスチャも、クック済みが無いテクスチャとして警告の対象になる（既定は無効）。
        void SetCookedExpected(bool bCookedExpected) noexcept { m_bCookedExpected = bCookedExpected; }
        [[nodiscard]] bool IsCookedExpected() const noexcept { return m_bCookedExpected; }

        void ResetManifest();
        void SetManifest(const AssetManifest &manifest);
        [[nodiscard]] bool LoadManifestFromJsonText(const Container::String &jsonText, Container::AnsiStringView sourceName = {});

        [[nodiscard]] AssetManifestResolveResult FindCookedVariant(Container::AnsiStringView logicalPath,
                                                                   AssetKind kind,
                                                                   Container::AnsiStringView variant = AssetManifest::DefaultVariant) const;

        [[nodiscard]] AssetResolveResult ResolveAsset(const AssetResolveRequest &request) const;

        [[nodiscard]] AssetCookedOpenResult OpenCookedEntry(const AssetCookedReference &reference,
                                                            uint64_t maxPackageBytes = UINT64_MAX) const;
        void SetPackageReadMode(AssetPackageReadMode mode) noexcept { m_PackageReadMode = mode; }
        [[nodiscard]] AssetPackageReadMode GetPackageReadMode() const noexcept { return m_PackageReadMode; }
        // Indexed でエントリの中身を検証する条件を設定する。先頭が NVPK で識別子が壊れていれば、
        // ヘッダだけを読んで失敗する。先頭が NVPK でない旧形式と WholeFile では全体を読んで検証する。
        void SetVerifyMode(AssetVerifyMode mode) noexcept { m_VerifyMode = mode; }
        [[nodiscard]] AssetVerifyMode GetVerifyMode() const noexcept { return m_VerifyMode; }

        // クック済みのエントリの位置だけを返す。マニフェストにクック済みの参照がなければ、
        // ファイルを開かずに false を返す。失敗時は outRange を変更しない。
        // Indexed では、先頭が NVPK で識別子が壊れているときはヘッダだけを読んで false を返す。
        // 索引がある場合、None は中身を読まない。IndexOnly は未検証のときだけ、Full は毎回検証する。
        // IndexOnly では、中身が索引と一致しなかったエントリは、同じパッケージの索引が
        // キャッシュにある間、読み直さずに false を返す。
        // 先頭が NVPK でない旧形式と WholeFile ではパッケージ全体を読んで検証する。
        // 保存バイト列の検証で破損を検出すると false を返す。
        // 圧縮エントリは展開後の先頭を基準にする。範囲読み時に必要なチャンクだけを展開し、
        // エントリ全体のハッシュは再計算しない。
        [[nodiscard]] bool TryResolveCookedRange(Container::AnsiStringView logicalPath,
                                                 AssetKind kind,
                                                 AssetCookedRange &outRange,
                                                 Container::AnsiString *pOutReason = nullptr,
                                                 Container::AnsiStringView variant = AssetManifest::DefaultVariant) const;

        // ResolveAsset の結果から、再読込せずに範囲読みの要求と位置を求める。
        // 圧縮エントリは Request に保存位置を含め、BaseOffset を 0 にする。
        // クック済みのエントリを使えないときは false を返す。
        [[nodiscard]] static bool TryMakeCookedRange(const AssetResolveResult &resolved,
                                                     AssetCookedRange &outRange,
                                                     Container::AnsiString *pOutReason = nullptr);

        // クック済みのパッケージを読むファイル読み込み（アセット root を持つ）。範囲読みはここから行う。
        [[nodiscard]] const AssetFileReader &GetCookedFileReader() const noexcept { return m_FileReader; }

        [[nodiscard]] AssetResolveResult ResolveAsset(Container::AnsiStringView logicalPath,
                                                      AssetKind kind,
                                                      Container::AnsiStringView variant = AssetManifest::DefaultVariant,
                                                      AssetFallbackMode fallbackMode = AssetFallbackMode::FailOnCookedFailure) const;

        // Manifest enumeration accessors. Delegate to the privately-held manifest so callers
        // (e.g. the NorvesLib Bridge adapter's asset.getManifest) can list cooked references
        // without reaching into AssetManifest directly. Bounds are the caller's responsibility:
        // index must be < GetAssetCount(). When no manifest is loaded, GetAssetCount() is 0.
        [[nodiscard]] size_t GetAssetCount() const noexcept;
        [[nodiscard]] const AssetCookedReference &GetAssetReference(size_t index) const noexcept;

    private:
        [[nodiscard]] AssetCookedOpenResult OpenCookedEntryWholeFile(const AssetCookedReference &reference,
                                                                     uint64_t maxPackageBytes,
                                                                     bool bReadPayload) const;
        [[nodiscard]] AssetCookedOpenResult OpenCookedEntryInternal(const AssetCookedReference &reference,
                                                                    uint64_t maxPackageBytes,
                                                                    bool bReadPayload) const;

        Container::TSharedPtr<AssetPackageStore> m_PackageStore;
        AssetPackageReadMode m_PackageReadMode = AssetPackageReadMode::Indexed;
        AssetVerifyMode m_VerifyMode = GetDefaultAssetVerifyMode();
        AssetManifest m_Manifest;
        AssetFileReader m_FileReader;
        AssetFileReader m_LooseFileReader;
        Container::AnsiString m_AssetRoot;
        Container::AnsiString m_LooseAssetRoot;
        bool m_bTreatSrgbTexturesAsLinear = false;
        bool m_bCookedExpected = false;
    };
}
