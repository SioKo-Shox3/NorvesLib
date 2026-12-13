#pragma once

namespace NorvesLib::Core::Diagnostics
{

    /**
     * @brief ビルドを見分ける情報(ビルド ID の材料)
     *
     * 中身は cmake/GenerateBuildInfo.cmake が毎ビルドで生成する BuildInfo.cpp(ビルドのディレクトリ)にある。
     * ビルドの時刻は含めない。同じソース・同じ構成からは同じ中身になる。
     */
    struct BuildInfo
    {
        /** @brief 版(ルートの project(NorvesLib VERSION ...)。例 "0.1.0") */
        const char* Version;

        /** @brief git の短いハッシュ。git の無い環境では "nogit" */
        const char* GitHash;

        /** @brief ビルドしたときの作業ツリーに未コミットの変更があったか */
        bool bDirty;

        /** @brief HEAD のコミットの日時(ISO 8601)。git の無い環境では空文字 */
        const char* GitTime;

        /** @brief 構成名(Debug・RelWithDebInfo・Release・MinSizeRel) */
        const char* Config;
    };

    /**
     * @brief このビルドの情報を返す
     *
     * @return プログラムの終わりまで有効な参照
     */
    const BuildInfo& GetBuildInfo();

    /**
     * @brief ビルド ID の表示形を返す
     *
     * 形は "<版>+<git の短いハッシュ>" で、dirty なら末尾に ".dirty" が付く
     * (例 "0.1.0+a1b2c3d"、"0.1.0+a1b2c3d.dirty"。git の無い環境は "0.1.0+nogit")。
     *
     * @return プログラムの終わりまで有効な NUL 終端の文字列
     */
    const char* GetBuildIdString();

} // namespace NorvesLib::Core::Diagnostics
