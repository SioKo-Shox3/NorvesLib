// 環境データの JSON ファイルを UTF-8 BOM を除いたバイト列として読み込む。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>
#include <filesystem>

namespace NorvesLib::Core::Environment
{
    /**
     * @brief 環境データのファイルの場所を返す。根が空なら作業ディレクトリからの相対パスのまま、空でなければ根を
     * 資産のルートとみなし、相対パスの先頭の "Assets/" を除いてその下に置く。UTF-8 のパスを wide にして返す
     * (非 ASCII のルートでも開ける)。変換できなければ空を返す。
     */
    std::filesystem::path MakeEnvironmentFilePath(const Container::String& rootDirectory, const Container::String& relativePath);

    /** @brief 根(資産のルート)の下の環境データを読む。根が空なら作業ディレクトリを使う。失敗時は出力バイト列を変更しない。 */
    bool ReadEnvironmentDataFile(const Container::String& rootDirectory, const Container::String& relativePath,
                                 Container::VariableArray<uint8_t>& outBytes, Container::String* pOutError);
} // 名前空間 NorvesLib::Core::Environment
