// ランタイムと AssetCook が同じ鍵で SPIR-V を扱うためのディスクキャッシュと配布用バンドル。
#pragma once

#include "Asset/ShaderBundleFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Rendering/DepthConvention.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    using Container::String;

    /** @brief 前回の戻り値を seed に渡すと、バイト列を連結した場合と同じ値を得る。 */
    uint64_t ComputeFnv1a64(Container::Span<const uint8_t> bytes,
                            uint64_t seed = Asset::ShaderBundleFormatV0::Fnv1a64OffsetBasis) noexcept;

    struct ShaderCacheKey
    {
        uint64_t Hi = 0;
        uint64_t Lo = 0;
        bool operator==(const ShaderCacheKey&) const = default;
    };

    String ShaderCacheKeyToHex(const ShaderCacheKey& key);

    /**
     * @brief ソース、include の中身、深度の規約、stage、entry、コンパイラの版、変体、defines の
     * どれが変わっても鍵が変わる。include の中身と深度の規約は展開後のソースに含める。
     * stage には単一のステージを指定する。対応する名前がなければ両方の値が 0 の鍵を返す。
     */
    ShaderCacheKey ComputeShaderCacheKey(const String& expandedSource, RHI::ShaderStage stage, const String& entryPoint,
                                         const String& toolchainFingerprint, const String& variantFingerprint, const String& defines);

    const char* GetShaderStageManifestName(RHI::ShaderStage stage) noexcept;
    bool TryParseShaderStageManifestName(const String& name, RHI::ShaderStage& outStage) noexcept;
    String NormalizeShaderFileName(const String& filename);
    String MakeShaderFileNameRelativeToDirectory(const String& filename, const String& shaderDirectory);
    String MakeShaderBundleEntryName(const String& filename, RHI::ShaderStage stage, const String& entryPoint);
    String MakeShaderVariantFingerprint(const String& compilerVariant, DepthConventionMode depthMode);
    bool IsPlausibleSpirv(Container::Span<const uint8_t> bytes) noexcept;

    // ヘッダの各数値はリトルエンディアンの uint64。ヘッダの直後に SPIR-V を置く。
    namespace ShaderDiskCacheFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'S', 'P', 'C', 'v', '0', '\0'};
        inline constexpr size_t HeaderSize = 48;

        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t SpirvSize = 8;
            inline constexpr size_t SpirvFnv = 16;
            inline constexpr size_t KeyHi = 24;
            inline constexpr size_t KeyLo = 32;
            inline constexpr size_t Reserved = 40;
        }

        static_assert(HeaderOffset::Reserved + sizeof(uint64_t) == HeaderSize);
    } // namespace ShaderDiskCacheFormatV0

    class ShaderDiskCache
    {
    public:
        bool Initialize(const String& directory);
        bool IsEnabled() const noexcept;
        const String& GetDirectory() const noexcept;
        String GetEntryPath(const ShaderCacheKey& key) const;
        bool TryRead(const ShaderCacheKey& key, Container::VariableArray<uint8_t>& outSpirv) const;
        bool Write(const ShaderCacheKey& key, Container::Span<const uint8_t> spirv) const;

    private:
        String m_Directory;
    };

    struct ShaderBundleBuildEntry
    {
        String Name;
        ShaderCacheKey Key;
        Container::VariableArray<uint8_t> Spirv;
        uint64_t VariantFingerprint = 0;
    };

    /** @brief entries を変体の指紋、項目名の順で昇順に並べ替え、同一の本体を共有して出力する。 */
    bool BuildShaderBundle(Container::VariableArray<ShaderBundleBuildEntry>& entries, uint64_t toolchainFingerprint,
                           Container::VariableArray<uint8_t>& outBytes, String& outError);

    enum class ShaderBundleLookup : uint8_t
    {
        Found,
        NotFound,
        Corrupt
    };

    class ShaderBundle
    {
    public:
        bool LoadFromFile(const String& path, String& outError);
        bool LoadFromBytes(Container::VariableArray<uint8_t>&& bytes, String& outError);
        bool IsLoaded() const noexcept;
        uint32_t GetEntryCount() const noexcept;
        uint64_t GetToolchainFingerprint() const noexcept;
        uint32_t GetVariantCount() const noexcept;
        bool HasVariant(uint64_t variantFingerprint) const noexcept;
        /** @brief バンドルが所有する変体の指紋を昇順で返す。有効期間は Find の outSpirv と同じ。 */
        Container::Span<const uint64_t> GetVariantFingerprints() const noexcept;

        /**
         * @brief Found のとき、outSpirv はこのバンドルが所有するバイト列を参照する。
         * 再読み込み（失敗を含む）、代入、移動、破棄の前まで有効。
         */
        ShaderBundleLookup Find(uint64_t variantFingerprint, const String& name, Container::Span<const uint8_t>& outSpirv,
                                ShaderCacheKey* outKey = nullptr) const;

    private:
        Container::VariableArray<uint8_t> m_Bytes;
        Container::VariableArray<uint64_t> m_VariantFingerprints;
    };
} // namespace NorvesLib::Core::Rendering
