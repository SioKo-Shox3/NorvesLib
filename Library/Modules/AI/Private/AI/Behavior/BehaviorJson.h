// 行動の定義を読むときに使う JSON の検査とエラーの書式をまとめる。
#pragma once

#include "Text/JsonDocument.h"
#include <initializer_list>

namespace NorvesLib::Modules::AI::BehaviorJson
{
    /// 拒否した項目のパスと理由を空白でつないで false を返す。パスが空なら理由だけを記録する。
    bool Fail(Core::Container::String& error, const Core::Container::String& path, const char* reason);

    /// パスにキーをドットでつなぐ。パスが空ならキーだけを返す。
    Core::Container::String Join(const Core::Container::String& path, const char* key);

    /// パスの末尾に配列の添字を角括弧で囲んで付ける。
    Core::Container::String Index(const Core::Container::String& path, size_t index);

    /// UTF-8 の BOM を除いて解析し、構文や文字コードの誤り、64 段を超える入れ子、double の範囲外の数を拒否する。
    bool ParseDocument(Core::Container::Span<const uint8_t> bytes, Core::JsonDocument& out,
                       Core::Container::String& error);

    /// オブジェクト以外の値、許可していないキー、重複するキーを拒否する。
    bool CheckKeys(const Core::JsonValue& object, const Core::Container::String& path,
                   Core::Container::Span<const char* const> allowed, Core::Container::String& error);

    /// 許可するキーを列挙し、オブジェクト以外の値、未知のキー、重複するキーを拒否する。
    bool CheckKeys(const Core::JsonValue& object, const Core::Container::String& path,
                   std::initializer_list<const char*> allowed, Core::Container::String& error);

    // 以下の読み取り関数は必須キーの欠落を拒否し、任意のキーがなければ出力を変えずに成功する。

    /// 数値以外、有限の float に収まらない値、指定した上下限を外れる値を拒否する。
    bool ReadFloat(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                   float& out, bool required, float minValue, float maxValue, Core::Container::String& error);

    /// 指定範囲の整数だけを受け付け、小数点や指数のある表記を拒否する。
    bool ReadInt(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                 int32_t& out, bool required, int32_t minValue, int32_t maxValue, Core::Container::String& error);

    /// JSON の真偽値以外を拒否する。
    bool ReadBool(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                  bool& out, bool required, Core::Container::String& error);

    /// 文字列以外を拒否する。allowEmpty が false なら空文字列も拒否する。
    bool ReadString(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                    Core::Container::String& out, bool required, bool allowEmpty, Core::Container::String& error);

    /// 範囲内の有限な数が 2 個並ぶ配列だけを受け付け、先頭の値が次の値より大きければ拒否する。
    bool ReadFloatPair(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                       float& outMin, float& outMax, bool required, float minValue, float maxValue,
                       Core::Container::String& error);

    /// 範囲内の有限な数が count 個並ぶ配列だけを受け付け、全要素の検査後に out へ書き込む。
    bool ReadFloatArray(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                        float* out, size_t count, bool required, float minValue, float maxValue,
                        Core::Container::String& error);

    /// 半角英数字とアンダースコアだけで構成した 1〜64 文字の名前を受け付ける。
    bool IsValidName(Core::Container::AnsiStringView name);

    /// 文字列以外と、IsValidName の条件を満たさない名前を拒否する。
    bool ReadName(const Core::JsonValue& object, const char* key, const Core::Container::String& path,
                  Core::Container::String& out, bool required, Core::Container::String& error);
} // namespace NorvesLib::Modules::AI::BehaviorJson
