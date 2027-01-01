// 地形スペックの各層で使う JSON の読み取りと入力ファイルの処理をまとめる。
#pragma once
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Text/JsonDocument.h"
#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook::TerrainSpecInput
{
    using Core::JsonValue;
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;

    // パスを UTF-8 で返す。変換できない場合はその旨を示す文を返す。
    [[nodiscard]] AnsiString DescribePath(const std::filesystem::path& path);

    // ファイル名、項目名、値と修正方法を error に書き、false を返す。
    [[nodiscard]] bool FailField(const std::filesystem::path& path, const AnsiString& field, const JsonValue& value,
                                 const char* guidance, AnsiString& error);

    // 許可されていないキーや重複したキーがあれば false を返す。
    [[nodiscard]] bool CheckKeys(const JsonValue& object, const char* parent, const char* const* keys, size_t count,
                                 const std::filesystem::path& path, AnsiString& error);

    // 文字列を UTF-8 で out に書く。文字列以外、空文字列、NUL を含む文字列、不正な Unicode は拒否する。
    [[nodiscard]] bool ReadText(const JsonValue& value, const std::filesystem::path& path, const char* field,
                                AnsiString& out, AnsiString& error);

    // 有限の数値を out に書く。それ以外は false を返す。
    [[nodiscard]] bool ReadNumber(const JsonValue& value, const std::filesystem::path& path, const char* field,
                                  double& out, AnsiString& error);

    // 両端を含む指定範囲の整数を out に書く。小数や指数を使った表記も拒否する。
    [[nodiscard]] bool ReadInteger(const JsonValue& value, const std::filesystem::path& path, const char* field,
                                   uint32_t minimum, uint32_t maximum, uint32_t& out, const char* guidance, AnsiString& error);

    // 相対パスはスペックの親ディレクトリを基準に解決する。不正な文字列や不完全な絶対パスは拒否する。
    [[nodiscard]] bool ReadSpecPath(const JsonValue& value, const std::filesystem::path& specPath, const AnsiString& field,
                                    std::filesystem::path& out, AnsiString& error);

    [[nodiscard]] AnsiString ChildField(const AnsiString& parent, const char* key);
    [[nodiscard]] AnsiString IndexedField(const AnsiString& parent, size_t index);

    // オブジェクト以外の値や、CheckKeys の検査に通らないオブジェクトには false を返す。
    [[nodiscard]] bool CheckObject(const JsonValue& value, const AnsiString& field, const char* const* keys, size_t count,
                                   const std::filesystem::path& path, AnsiString& error);

    enum class NumberRange { Any, NonNegative, Positive, Unit };

    struct NumberField
    {
        const char* Key;
        double* Destination;
        NumberRange Range = NumberRange::Any;
    };

    // 指定のある項目だけを順に読み、有限の数値でないか範囲外なら false を返す。
    [[nodiscard]] bool ReadNumberFields(const JsonValue& object, const AnsiString& parent, const NumberField* numbers, size_t count,
                                        const std::filesystem::path& path, AnsiString& error);

    // ファイル全体を bytes に読む。読み取りや領域の確保に失敗したら detail に理由を書き、false を返す。
    [[nodiscard]] bool ReadBinary(const std::filesystem::path& path, VariableArray<uint8_t>& bytes, AnsiString& detail);

    // ファイルの長さ、内容の順にハッシュを更新する。
    void HashFile(uint64_t& hash, Span<const uint8_t> bytes);
} // namespace NorvesLib::Tools::AssetCook::TerrainSpecInput
