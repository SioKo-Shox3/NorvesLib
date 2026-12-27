#pragma once

#include "Asset/AssetReadRequest.h"
#include "Container/StringView.h"

namespace NorvesLib::Core::Asset
{
    class AssetFileReader
    {
    public:
        /** @brief 実行時の資産のルート(GEngine.GetRuntimePaths().GetAssetRoot())を既定のルートにする */
        AssetFileReader();
        explicit AssetFileReader(const Container::AnsiString &defaultAssetRoot);

        // ファイルを読まずにパスを解決する。成功時は Status と Path を参照する。
        [[nodiscard]] AssetReadResult ResolvePath(const AssetReadRequest &request) const;

        [[nodiscard]] AssetReadResult Read(const AssetReadRequest &request) const;
        [[nodiscard]] AssetReadResult Read(Container::AnsiStringView inputPath) const;

        /**
         * @brief ファイルの offset から size バイトだけを読む（全体は読まない）。
         *
         * 結果の Blob は読んだ範囲だけを持ち、FileSize はファイル全体の大きさ。範囲がファイルの外、または size が 0 の
         * ときは失敗する（ReadFailed / InvalidRequest）。
         */
        [[nodiscard]] AssetReadResult ReadRange(const AssetReadRequest &request, uint64_t offset, size_t size) const;

        /**
         * @brief 解決済みのパスでファイルを開けなかった理由を返す。
         * リンクはリンク自体の有無で判定し、リンク先だけが存在しない場合は OpenFailed を返す。
         */
        [[nodiscard]] static AssetReadStatus DiagnoseOpenFailure(const Container::AnsiString &resolvedPath);

        /** @brief 開発の構成のコンパイル時の資産のルート。配布の構成では空 */
        [[nodiscard]] static Container::AnsiString GetCompiledDefaultAssetRoot();

    private:
        struct RangeSpec
        {
            uint64_t Offset = 0;
            size_t Size = 0;
        };

        [[nodiscard]] AssetReadResult ReadInternal(const AssetReadRequest &request, const RangeSpec *range) const;

        Container::AnsiString m_DefaultAssetRoot;
    };
}
