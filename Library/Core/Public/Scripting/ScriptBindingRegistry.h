// スクリプトの型と関数を登録する共通インターフェースを定義する。
#pragma once

#include <cstdint>

#include <angelscript.h>

namespace NorvesLib::Core
{
    /// スクリプトの宣言を登録する。GameThread 専用。
    /// 登録と名前空間の設定は成功時に true を返し、失敗時は宣言と出どころをログに出して false を返す。
    class IScriptBindingRegistry
    {
    public:
        /// 登録インターフェースを破棄する。
        virtual ~IScriptBindingRegistry() = default;

        /// アドオンの登録関数などに渡すエンジンを取得する。直接登録した場合の失敗は、この口のログと失敗件数に含まれない。
        virtual asIScriptEngine* GetEngine() = 0;

        /// 以後の登録に使う名前空間を設定する。"" で大域へ戻す。
        virtual bool SetDefaultNamespace(const char* nameSpace) = 0;

        /// オブジェクト型を名前、バイト数、フラグで登録する。
        virtual bool RegisterObjectType(const char* name, int byteSize, asDWORD flags) = 0;

        /// オブジェクト型のプロパティを宣言とバイトオフセットで登録する。
        virtual bool RegisterObjectProperty(const char* objectName, const char* declaration, int byteOffset) = 0;

        /// オブジェクト型のメソッドを宣言と呼び出し規約で登録する。
        virtual bool RegisterObjectMethod(const char* objectName, const char* declaration, const asSFuncPtr& function,
                                          asDWORD callConvention, void* auxiliary = nullptr) = 0;

        /// オブジェクト型の構築や破棄などの振る舞いを登録する。
        virtual bool RegisterObjectBehaviour(const char* objectName, asEBehaviours behaviour, const char* declaration,
                                             const asSFuncPtr& function, asDWORD callConvention, void* auxiliary = nullptr) = 0;

        /// 大域関数を宣言と呼び出し規約で登録する。
        virtual bool RegisterGlobalFunction(const char* declaration, const asSFuncPtr& function, asDWORD callConvention,
                                            void* auxiliary = nullptr) = 0;

        /// 大域プロパティを宣言と格納先のアドレスで登録する。
        virtual bool RegisterGlobalProperty(const char* declaration, void* pointer) = 0;

        /// 列挙型を登録する。
        virtual bool RegisterEnum(const char* typeName) = 0;

        /// 登録済みの列挙型に名前付きの値を登録する。
        virtual bool RegisterEnumValue(const char* typeName, const char* valueName, int value) = 0;

        /// スクリプトの関数型を宣言で登録する。
        virtual bool RegisterFuncdef(const char* declaration) = 0;

        /// この口の作成から登録と名前空間の設定に失敗した累計件数を取得する。
        virtual uint32_t GetFailureCount() const = 0;
    };
} // namespace NorvesLib::Core
