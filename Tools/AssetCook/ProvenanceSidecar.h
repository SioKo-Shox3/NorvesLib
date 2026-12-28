#pragma once
#include "Asset/AssetManifest.h"
#include "Container/Span.h"
#include <filesystem>
#include <fstream>

namespace NorvesLib::Tools::AssetCook
{
    struct ProvenanceCliOptions;

    // 1 つの入力に付ける生成元の記録。入口で 1 度だけ読み、以後は値で運ぶ。
    struct CookProvenance
    {
        bool bPresent = false;
        Core::Asset::AssetProvenance Value;
        // 探したファイルの絶対パスを正規化して残す。仕様に記録を直接書いた場合や探さなかった場合は空。
        std::filesystem::path FilePath;
        bool bFilePresent = false;
        uint64_t FileSize = 0, FileHash = 0;
        bool bStale = false; // output_hash が主ファイルのハッシュと異なる。
        Core::Container::AnsiString SourceHashHex; // 主ファイルと照合していなければ空。
    };

    // 明示したファイルを優先し、自動で探した .prov.json の不在だけを許す。
    [[nodiscard]] bool LoadCookProvenance(const std::filesystem::path& source, const std::filesystem::path& explicitPath,
                                          CookProvenance& out, Core::Container::AnsiString& error);
    // ファイルの有無、大きさ、ハッシュを読み込み時の状態と照合する。
    [[nodiscard]] bool VerifyCookProvenanceFile(const CookProvenance& provenance, Core::Container::AnsiString& error);
    // output_hash があれば主ファイルのバイトの FNV-1a64 と照合する。
    void CompareCookProvenanceSource(CookProvenance& provenance, uint64_t sourceHash);
    // 照合した時点の主ファイルと、実際に使う入力を比べる。未照合ならハッシュを計算しない。
    [[nodiscard]] bool VerifyCookProvenanceSource(const CookProvenance& provenance, const std::filesystem::path& source,
                                                  uint64_t sourceHash, Core::Container::AnsiString& error);
    [[nodiscard]] bool VerifyCookProvenanceSource(const CookProvenance& provenance, const std::filesystem::path& source,
                                                  Core::Container::Span<const uint8_t> bytes, Core::Container::AnsiString& error);

    // パスから入力を読み直す処理が終わるまで、照合済みの主ファイルを開いておく。
    class CookProvenanceSourceGuard
    {
    public:
        [[nodiscard]] bool Open(const CookProvenance& provenance, const std::filesystem::path& source,
                                Core::Container::AnsiString& error);
        void Close();

    private:
        std::ifstream m_file;
    };

    void WarnCookProvenance(Core::Container::AnsiStringView logicalPath, const CookProvenance& provenance);
    // 入力に記録があるときだけ、今回の出力のエントリに写す。
    void ApplyCookProvenance(const CookProvenance& provenance, Core::Asset::AssetCookedReference& reference);
    // 単体の CLI で記録を読み、照合と警告の後に指定に従って続行を判定する。
    [[nodiscard]] bool PrepareSingleCookProvenance(const std::filesystem::path& source,
                                                   Core::Container::AnsiStringView logicalPath,
                                                   const ProvenanceCliOptions& options, CookProvenance& out,
                                                   Core::Container::AnsiString& error);
}
