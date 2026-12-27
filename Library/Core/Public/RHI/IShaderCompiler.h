#pragma once

#include "RHITypes.h"
#include "Container/Containers.h"
#include <cstdint>

namespace NorvesLib::RHI
{
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Container::TSharedPtr;
    using NorvesLib::Core::Container::VariableArray;

    /**
     * @brief シェーダーコンパイル結果
     */
    struct ShaderCompileResult
    {
        /** @brief コンパイル成功フラグ */
        bool bSuccess = false;

        /** @brief コンパイル済みバイトコード（SPIR-V, DXIL等） */
        VariableArray<uint8_t> ByteCode;

        /** @brief エラー/警告メッセージ */
        String ErrorMessage;
    };

    /** @brief シェーダーのソース以外でコンパイル結果を決める情報 */
    struct ShaderCompilerFingerprint
    {
        /**
         * @brief コンパイラの版と手動で上げる改訂番号。
         * 版や改訂番号が違っても SPIR-V はデバイスで使えるため、バンドルとの不一致は警告にとどめる。
         */
        String Toolchain;

        /**
         * @brief 出力を変える設定（対象環境、最適化の段階、コンパイラが追加する定義）。
         * 設定が異なる SPIR-V はデバイスで使えないことがある。
         */
        String Variant;
    };

    /**
     * @brief シェーダーコンパイラインターフェース
     *
     * シェーダーソースコードをGPU用バイトコードにコンパイルする
     * RHI抽象インターフェースです。
     * 各レンダリングAPI（Vulkan, DirectX等）が固有の実装を提供します。
     *
     * 使用例:
     * ```cpp
     * auto compiler = device->CreateShaderCompiler();
     * auto result = compiler->CompileFromSource(glslSource, ShaderStage::Vertex, "shader.vert");
     * if (result.bSuccess)
     * {
     *     // result.ByteCode を使用してシェーダーを作成
     * }
     * ```
     */
    class IShaderCompiler
    {
    public:
        virtual ~IShaderCompiler() = default;

        /**
         * @brief コンパイラの指紋を返す。
         * 空は指紋を持たないコンパイラを示す。その場合は空の文字列でキャッシュの鍵を作る。
         */
        virtual ShaderCompilerFingerprint GetFingerprint() const
        {
            return {};
        }

        /**
         * @brief ソースコードからシェーダーをコンパイル
         * @param source シェーダーソースコード
         * @param stage シェーダーステージ（RayGen/Miss/ClosestHit/AnyHit/Intersection/Callableを含む）
         * @param filename デバッグ用ファイル名
         * @param entryPoint エントリーポイント名
         * @return コンパイル結果
         */
        virtual ShaderCompileResult CompileFromSource(
            const String &source,
            ShaderStage stage,
            const String &filename = "shader",
            const String &entryPoint = "main") = 0;

        /**
         * @brief ファイルからシェーダーを読み込みコンパイル
         * @param filePath シェーダーファイルパス
         * @param stage シェーダーステージ（RayGen/Miss/ClosestHit/AnyHit/Intersection/Callableを含む）
         * @param entryPoint エントリーポイント名
         * @return コンパイル結果
         */
        virtual ShaderCompileResult CompileFromFile(
            const String &filePath,
            ShaderStage stage,
            const String &entryPoint = "main") = 0;
    };

    // スマートポインタエイリアス
    using ShaderCompilerPtr = TSharedPtr<IShaderCompiler>;

} // namespace NorvesLib::RHI
