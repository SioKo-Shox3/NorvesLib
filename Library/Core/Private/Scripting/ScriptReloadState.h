// リロード時にスクリプトのメンバを引き継ぐ関数とその結果を宣言する。
#pragma once

#include <angelscript.h>
#include <cstdint>

namespace NorvesLib::Core::Scripting
{
    struct ScriptReloadStateResult
    {
        uint32_t CopiedCount = 0;       // コピーしたメンバの数
        uint32_t TypeMismatchCount = 0; // 新しい側が対象の型で、同名の旧メンバと型が違った数
    };

    /// GameThread 専用。名前と型が一致する float・int・bool・string・Vector3・Quaternion の値を引き継ぐ。
    /// スクリプトは実行しない。同じオブジェクトなら何もせず、アドレスを取得できないメンバは飛ばす。
    ScriptReloadStateResult CopyMatchingScriptState(asIScriptObject& previous, asIScriptObject& next);
} // 名前空間 NorvesLib::Core::Scripting
