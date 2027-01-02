#pragma once

#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Container/Span.h"
#include "CollisionCook.h"
#include "Resource/SkeletalImportOptions.h"
#include "SkeletalImportReport.h"
#include "MeshProcessing.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace NorvesLib::Core::Asset
{
    struct CookedTerrainData;
}

namespace NorvesLib::Core::Gltf
{
    enum class DataUriMime : uint8_t;
}

namespace NorvesLib::Core::AssetImport
{
    struct ImportSettingsFileOptions;
}

namespace NorvesLib::Tools::AssetCook
{
    // 正規化済みの論理パスをメッシュの焼き込みに使えるか調べる。
    [[nodiscard]] bool ValidateMeshLogicalPath(Core::Container::AnsiStringView logicalPath, Core::Container::AnsiString& error);

    // 拡張子（大文字小文字を問わない）または先頭の識別文字列で FBX を判定する。
    [[nodiscard]] bool IsFbxModelSource(const std::filesystem::path& path,
                                      Core::Container::Span<const uint8_t> head) noexcept;
    // 開ける場合は先頭も調べ、FBX なら理由を設定する。開けなければ拡張子だけで判定する。
    [[nodiscard]] bool RejectFbxModelSourceFile(const std::filesystem::path& path,
                                              Core::Container::AnsiString& error);

    // ノード変換と取り込み設定の適用に使うため、UV の領域も持つ。
    struct GltfSequenceVertex
    {
        float Position[3] = {};
        float Normal[3] = {};
        float TexCoord[2] = {}; // 常に 0
        float Velocity[3] = {}; // 属性がなければ 0
    };

    struct GltfSequenceFrameOptions
    {
        Core::Container::AnsiStringView VelocityAttribute;
        uint32_t MaxVertexCount = 0;
        uint32_t MaxTriangleCount = 0;
        uint64_t MaxInputBytes = 0; // 本体と外部バッファの合計バイト数の上限
    };

    struct GltfSequenceFrame
    {
        Core::Container::VariableArray<GltfSequenceVertex> Vertices;
        Core::Container::VariableArray<uint32_t> Indices; // 時計回りが表
        bool bHasVelocity = false;
        uint64_t SourceHash = 0; // 本体と外部バッファのハッシュ
    };

    // ノード変換を適用した 1 フレームを返す。成功したときだけ out を置き換える。
    [[nodiscard]] bool ReadGltfSequenceFrame(Core::Container::Span<const uint8_t> source,
                                             const std::filesystem::path& sourcePath,
                                             const GltfSequenceFrameOptions& options, GltfSequenceFrame& out,
                                             Core::Container::AnsiString& error);

    struct ClipOptimizeCookOptions;
    struct SkeletalBvhCookRequest;
    struct SkeletalBvhCookResult;

    enum class MeshImageRole : uint8_t
    {
        Albedo = 1,
        Normal = 2,
        Arm = 4,
        Emissive = 8
    };
    enum class MeshImagePayload : uint8_t
    {
        Encoded,
        RawRgba8
    };

    enum class MeshImageSourceRole : uint8_t
    {
        BaseColor,
        Occlusion,
        MetallicRoughness
    };

    struct MeshImageSource
    {
        MeshImageSourceRole Role;
        Core::Gltf::DataUriMime Mime;
        uint32_t Width, Height;
    };

    class MeshEmbeddedImage
    {
    public:
        MeshEmbeddedImage() = default;
        MeshEmbeddedImage(const MeshEmbeddedImage&) = default;
        MeshEmbeddedImage(MeshEmbeddedImage&&) noexcept = default;
        MeshEmbeddedImage& operator=(const MeshEmbeddedImage& other);
        MeshEmbeddedImage& operator=(MeshEmbeddedImage&&) noexcept = default;
        void Swap(MeshEmbeddedImage& other) noexcept;
        // 借用は元GLBだけに用いる。借用元はこの結果とGetBytesのviewより長く保持すること。
        // 所有へ切り替える場合は確保完了後に置換する。失敗入力では既存bytesを保持する。
        [[nodiscard]] bool SetBytes(Core::Container::Span<const uint8_t> bytes, bool bBorrow);
        [[nodiscard]] bool SetRawRgba8(Core::Container::Span<const uint8_t> bytes, uint32_t width, uint32_t height);
        Core::Container::Span<const uint8_t> GetBytes() const noexcept;
        bool IsBorrowed() const noexcept;

        uint64_t ImageIndex = 0;
        uint8_t Roles = 0;
        MeshImagePayload Payload = MeshImagePayload::Encoded;
        uint32_t Width = 0, Height = 0;
        Core::Container::AnsiString LogicalPath;
        Core::Container::AnsiString Format;
        uint64_t SourceHash = 0;
        // 合成や焼き込みに使った元画像。報告専用で、ハッシュの計算やキャッシュの照合には使わない。
        Core::Container::VariableArray<MeshImageSource> SourceImages;
    private:
        Core::Container::VariableArray<uint8_t> m_OwnedBytes;
        Core::Container::Span<const uint8_t> m_BorrowedBytes;
    };

    struct MeshCookResult
    {
        Core::Container::VariableArray<uint8_t> NvmeshBytes;
        // メッシュの生成に使った外部ファイルの絶対パス。
        Core::Container::VariableArray<std::filesystem::path> InputFiles;
        uint32_t VersionMajor = 0;
        uint32_t DuplicateMaterialNameGroups = 0, FirstDuplicateMaterialIndex = UINT32_MAX,
                 SecondDuplicateMaterialIndex = UINT32_MAX;
        Core::Container::VariableArray<MeshEmbeddedImage> EmbeddedImages;
        std::filesystem::path ImportSettingsPath;
        uint64_t ImportSettingsHash = 0;
        bool bHasImportSettings = false;
        uint64_t SourceHash = 0;
        uint32_t VertexCount = 0;
        uint32_t IndexCount = 0;
        uint32_t ClusterCount = 0;
        // 書き出した NVMESH の主版(0 か 1)。1 のときだけ下の LOD の階層の項目に値が入る。
        uint32_t FormatMajor = 0;
        uint32_t LODLevelCount = 1;
        // LOD の階層の焼き込み(溶接・クラスタ化・簡略化・書き出し・自己検証)にかかった時間
        uint32_t DagMilliseconds = 0;
        // 安全な簡略化が見つからず、簡略化せずに残したグループの数(階層が粗くなりにくくなる。0 が望ましい)
        uint32_t DagRejectedGroups = 0;
        // NVMESH v1.1 のページの詰め方(FormatMajor が 1 のときだけ)。根のページ(常駐。複数)の数・大きさの合計と、
        // 最も大きいグループがページの中で占めるバイト数(ページの上限は根のページも含めて 128 KiB)
        uint32_t PageCount = 0;
        uint32_t RootPageCount = 0;
        uint32_t RootPageBytes = 0;
        uint32_t RootPageClusterCount = 0;
        uint32_t RootPageMinLODLevel = 0;
        uint32_t MaxPageBytes = 0;
        uint32_t LargestGroupBytes = 0;
        bool bRepaired = false;
        MeshRepairReport Repair;
        bool bSimplified = false;
        MeshSimplifyReport Simplify;
        CollisionCookResult Collision;
    };

    struct SkeletalCookResult
    {
        Core::Container::VariableArray<uint8_t> NvskelBytes;
        std::filesystem::path ImportSettingsPath;
        uint64_t ImportSettingsHash = 0;
        bool bHasImportSettings = false;
        uint64_t SourceHash = 0;
        uint32_t VertexCount = 0;
        uint32_t IndexCount = 0;
        uint32_t JointCount = 0;
        uint32_t ClipCount = 0;
        Core::Skeletal::SkeletalGltfDecodeReport DecodeReport;
        uint32_t SubmeshCount = 0;
        uint32_t MaterialSlotCount = 0;
    };

    struct ModelImageFingerprint
    {
        uint64_t ImageIndex = 0;
        Core::Container::AnsiString LogicalPath;
        Core::Container::AnsiString Format;
        uint64_t SourceHash = 0;
    };
    struct ModelCookFingerprint
    {
        uint32_t DuplicateMaterialNameGroups = 0, FirstDuplicateMaterialIndex = UINT32_MAX,
                 SecondDuplicateMaterialIndex = UINT32_MAX;
        uint64_t SourceHash = 0;
        uint64_t ImportSettingsHash = 0;
        bool bHasImportSettings = false;
        std::filesystem::path ImportSettingsPath;
        Core::Container::VariableArray<ModelImageFingerprint> EmbeddedImages;
        // レポート用。nvmesh v0 の出力に使う glTF の画像番号を昇順で重複なく保持する。
        Core::Container::VariableArray<uint32_t> CookedImages;
        bool bHasCollision = false;
        uint64_t CollisionSourceHash = 0;
    };
    // 入力と設定のキャッシュ照合用。v0 は外部画像も読み、AO と金属度・粗さが別画像なら合成時にデコードする。
    // v1 は ARM の出力を決めるために画像を解析する。骨格モデルの画像はデコードしない。
    // geometry変換・cluster化・NVMESH/NVTEX出力は行わない。
    // 全metadataを所有し、失敗時outを保持する。成功はmodel自体のcook可能性を保証しない。
    [[nodiscard]] bool FingerprintModelCookSource(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, Core::Container::AnsiStringView sourcePath,
        Core::Container::AnsiStringView logicalPath, ModelCookFingerprint& outResult,
        Core::Container::AnsiString& error,
        const Core::AssetImport::ImportSettingsFileOptions* importOptions = nullptr,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions = nullptr);

    [[nodiscard]] bool IsSupportedMeshCookFormat(Core::Container::AnsiStringView format) noexcept;

    // 成功時のEmbeddedImagesはGLB画像だけsourceBytesを借用し、それ以外は結果が所有する。
    // GLB入力はoutResult自身が所有するstorageを参照しないこと。成功時にoutResultを置換する。
    [[nodiscard]] bool CookGltfToNvmesh(const uint8_t* sourceBytes,
                                        size_t sourceSize,
                                        Core::Container::AnsiStringView format,
                                        Core::Container::AnsiStringView sourcePath,
                                        Core::Container::AnsiStringView logicalPath, MeshCookResult &outResult,
                                        Core::Container::AnsiString &error,
                                        const Core::AssetImport::ImportSettingsFileOptions *importOptions = nullptr,
                                        uint32_t fallbackMinTriangles = 0,
                                        uint32_t dagRootMaxClusters = 0);

    // 起動画面の大きな球（石畳の高さマップ cobblestone_floor_09_disp_4k.png で変位した緯度経度の球）を作り、
    // NVMESH v1 に焼く（--generate displaced-sphere）。heightMapBytes は 16 ビットのグレーの PNG の中身。
    // 球の仕様は Rendering/MegaGeometry/StartupBigSphereSpec.h（実行時の生成と共有）。
    [[nodiscard]] bool CookDisplacedSphereToNvmesh(const uint8_t* heightMapBytes,
                                                   size_t heightMapSize,
                                                   Core::Container::AnsiStringView format,
                                                   Core::Container::AnsiStringView logicalPath,
                                                   MeshCookResult& outResult,
                                                   Core::Container::AnsiString& error,
                                                   uint32_t fallbackMinTriangles = 0,
                                                   uint32_t dagRootMaxClusters = 0);

    enum class TerrainTileSource : uint8_t
    {
        Procedural,
        Dem,
        Nvtrn,
        NvtrnOuter,
        NvtrnHoleLid,
    };

    // --generate の区画番号と入力の種類を読む。DEM・NVTRN の区画数は入力から決まるため、クック時に範囲を確かめる。
    // terrain-tile:nvtrn:hole-lid:<id> では outTileX に穴の番号（1～4294967295）、outTileZ に 0 を返す。
    [[nodiscard]] bool TryParseTerrainTileGenerate(Core::Container::AnsiStringView generate, uint32_t& outTileX,
                                                   uint32_t& outTileZ, TerrainTileSource& outSource);

    // --generate の値が "terrain-tile:dem-plain:<x>,<z>"（崖の細部を焼かない DEM の区画。形の解釈は "dem:" と同じで、
    // 撮り比べで崖の手続きの変形を切った版を別の論理パスへ焼くためのもの）か
    [[nodiscard]] bool IsTerrainTileCliffDetailOffGenerate(Core::Container::AnsiStringView generate);

    // 荒野の地形の区画 (tileX, tileZ) を高さ場（Rendering/Terrain/TerrainHeightField.h。Game と共有）から作り、
    // NVMESH v1 に焼く（--generate terrain-tile:<x>,<z>）。外周の頂点は階層のどの段でも動かさない。
    [[nodiscard]] bool CookTerrainTileToNvmesh(uint32_t tileX,
                                               uint32_t tileZ,
                                               Core::Container::AnsiStringView format,
                                               Core::Container::AnsiStringView logicalPath,
                                               MeshCookResult& outResult,
                                               Core::Container::AnsiString& error,
                                               uint32_t fallbackMinTriangles = 0,
                                               uint32_t dagRootMaxClusters = 0);

    // 荒野の DEM の格子（Rendering/Terrain/TerrainHeightField.h の WastelandTerrain::kDemGridDescriptorPath。Game と同じ
    // ファイル）の区画 (tileX, tileZ) を NVMESH v1 に焼く（--generate terrain-tile:dem:<x>,<z>）。区画の数と格子の間隔は
    // 格子の記述から決まり、格子のファイルの SHA-256 が記述の sha256 と違えば失敗する。inputBytes は一覧の source_path
    // （格子の記述）の中身で、高さ場の読む記述と同じでなければならない。外周の頂点は階層のどの段でも動かさない。
    // bAllowCliffDetail が偽なら、崖の細部（TerrainCliffDetail.h の細分と押し出し）を近景にも遠景にも焼かない。
    [[nodiscard]] bool CookTerrainDemTileToNvmesh(const uint8_t* inputBytes,
                                                  size_t inputSize,
                                                  uint32_t tileX,
                                                  uint32_t tileZ,
                                                  Core::Container::AnsiStringView format,
                                                  Core::Container::AnsiStringView logicalPath,
                                                  MeshCookResult& outResult,
                                                  Core::Container::AnsiString& error,
                                                  uint32_t fallbackMinTriangles = 0,
                                                  uint32_t dagRootMaxClusters = 0,
                                                  bool bAllowCliffDetail = true);

    // 区画と蓋の位置・法線・UV と三角形の頂点番号。外周区画は近景と接する辺の頂点数も返す。
    struct TerrainNvtrnTileVertex
    {
        float Position[3] = {};
        float Normal[3] = {};
        float TexCoord[2] = {};
    };

    struct TerrainNvtrnTileGeometry
    {
        Core::Container::VariableArray<TerrainNvtrnTileVertex> Vertices;
        Core::Container::VariableArray<uint32_t> Indices;
        uint32_t EdgeVertexCount = 0;
    };

    // 地表の穴を除き、残った升目が使う頂点だけを格子の行順に並べる。
    [[nodiscard]] bool BuildTerrainNvtrnTileGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t tileX, uint32_t tileZ, TerrainNvtrnTileGeometry& outGeometry, Core::Container::AnsiString& error);
    [[nodiscard]] bool BuildTerrainNvtrnOuterTileGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t tileX, uint32_t tileZ, TerrainNvtrnTileGeometry& outGeometry, Core::Container::AnsiString& error);

    // 指定した穴の全升目を 1 枚の蓋にまとめる。区画をまたいでも同じ格子点の頂点は共有する。
    [[nodiscard]] bool BuildTerrainNvtrnHoleLidGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t holeId, TerrainNvtrnTileGeometry& outGeometry, Core::Container::AnsiString& error);

    // NVTRN または地形 spec の区画を NVMESH v1 に焼く。spec の相対パスは inputPath の親を基準に解決する。
    // 地表の穴の升目には三角形を作らず、穴の縁と区画の外周の頂点を LOD の全段で固定する。
    [[nodiscard]] bool CookTerrainNvtrnTileToNvmesh(const uint8_t* inputBytes,
                                                    size_t inputSize,
                                                    const std::filesystem::path& inputPath,
                                                    uint32_t tileX,
                                                    uint32_t tileZ,
                                                    Core::Container::AnsiStringView format,
                                                    Core::Container::AnsiStringView logicalPath,
                                                    MeshCookResult& outResult,
                                                    Core::Container::AnsiString& error,
                                                    uint32_t fallbackMinTriangles = 0,
                                                    uint32_t dagRootMaxClusters = 0);

    // 外周の区画を焼く。穴に接する辺は近景の全頂点へ縫い、開いた境界を LOD の全段で固定する。
    [[nodiscard]] bool CookTerrainNvtrnOuterTileToNvmesh(const uint8_t* inputBytes,
                                                    size_t inputSize,
                                                    const std::filesystem::path& inputPath,
                                                    uint32_t tileX,
                                                    uint32_t tileZ,
                                                    Core::Container::AnsiStringView format,
                                                    Core::Container::AnsiStringView logicalPath,
                                                    MeshCookResult& outResult,
                                                    Core::Container::AnsiString& error,
                                                    uint32_t fallbackMinTriangles = 0,
                                                    uint32_t dagRootMaxClusters = 0);

    // NVTRN または地形 spec から穴の蓋を焼き、縁を LOD の全段で固定する。logicalPath は表の LidLogicalPath と一致させる。
    [[nodiscard]] bool CookTerrainNvtrnHoleLidToNvmesh(const uint8_t* inputBytes,
                                                    size_t inputSize,
                                                    const std::filesystem::path& inputPath,
                                                    uint32_t holeId,
                                                    Core::Container::AnsiStringView format,
                                                    Core::Container::AnsiStringView logicalPath,
                                                    MeshCookResult& outResult,
                                                    Core::Container::AnsiString& error,
                                                    uint32_t fallbackMinTriangles = 0,
                                                    uint32_t dagRootMaxClusters = 0);

    // DEM の隣り合う 2 区画（B は A の東か南の隣）をクックと同じ引数で LOD の階層まで焼き、境の頂点の位置・法線・UV が
    // 両区画でビット単位で同じで、どの段・根のクラスタの集まり・フォールバックの段でも境の開いた辺が元の 1 升目の辺のまま
    // （境の頂点が簡略化で動かない・消えない。境の 3 頂点で作る縦の折れの長い辺は 2 つの三角形が共有する）かを確かめる（AssetCook --check-terrain-dem-seam）。結果の行を outReport に
    // 書き、合否を outPass に入れる。確かめられない（格子を読めない・区画が隣でない）ときは false
    [[nodiscard]] bool CheckTerrainDemTileSeam(uint32_t tileAX,
                                               uint32_t tileAZ,
                                               uint32_t tileBX,
                                               uint32_t tileBZ,
                                               bool& outPass,
                                               Core::Container::AnsiString& outReport,
                                               Core::Container::AnsiString& error);

    [[nodiscard]] bool IsSupportedSkeletalCookFormat(Core::Container::AnsiStringView format) noexcept;

    [[nodiscard]] bool CookGltfToNvskel(const uint8_t* sourceBytes,
                                        size_t sourceSize,
                                        Core::Container::AnsiStringView format,
                                        Core::Container::AnsiStringView sourcePath,
                                        SkeletalCookResult& outResult,
                                        Core::Container::AnsiString& error,
                                        const Core::AssetImport::ImportSettingsFileOptions* importOptions = nullptr,
                                        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions = nullptr,
                                        SkeletalCookDiagnostics* outDiagnostics = nullptr);

    // I/Oのsource/sidecar locatorをnativeで渡す。既存narrow入口はASCII互換のwrapperとして残す。
    [[nodiscard]] bool FingerprintModelCookSourceNativePath(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
        Core::Container::AnsiStringView logicalPath, ModelCookFingerprint& outResult,
        Core::Container::AnsiString& error,
        const Core::AssetImport::ImportSettingsFileOptions* importOptions = nullptr,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions = nullptr,
        const ClipOptimizeCookOptions* clipOptimize = nullptr);
    // glTF/GLB の外部バッファと画像の URI のうち、読み込み側が受け付けるものだけを調べる。
    // 参照先が実在するファイルなら、中身を読まずにパスを集める。
    // 文書を解析できないときは空の一覧で成功し、元のモデルのフォルダを正規化できないときは失敗する。
    [[nodiscard]] bool CollectGltfExternalFilePaths(
        Core::Container::Span<const uint8_t> source, const std::filesystem::path& sourcePath,
        Core::Container::VariableArray<std::filesystem::path>& outPaths, Core::Container::AnsiString& error);
    // v0 の primitive が使う材質から、テクスチャの論理パスを重複なく辞書順に集める。
    // nvmesh v0 では cookedImages（出力に使った glTF の画像番号、昇順）にある画像を除く。骨格 v0 では空の一覧を渡す。
    // 照合済みの glTF/GLB 本体のバイト列だけを使い、外部ファイルは読み込まない。
    [[nodiscard]] bool CollectModelV0TextureReferences(
        Core::Container::Span<const uint8_t> source, Core::Container::AnsiStringView logicalPath,
        Core::Container::Span<const uint32_t> cookedImages,
        Core::Container::VariableArray<Core::Container::AnsiString>& out, Core::Container::AnsiString& error);
    [[nodiscard]] bool CookGltfToNvmeshNativePath(
        const uint8_t *sourceBytes, size_t sourceSize, Core::Container::AnsiStringView format,
        const std::filesystem::path &sourcePath, Core::Container::AnsiStringView logicalPath, MeshCookResult &outResult,
        Core::Container::AnsiString &error, const Core::AssetImport::ImportSettingsFileOptions *importOptions = nullptr,
        uint32_t fallbackMinTriangles = 0, uint32_t dagRootMaxClusters = 0);
    // 静的メッシュの修復後、簡略化の前に衝突形状だけを作る。
    [[nodiscard]] bool CookGltfCollisionNativePath(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
        Core::Container::AnsiStringView logicalPath, CollisionCookResult& outResult,
        Core::Container::AnsiString& error, const Core::AssetImport::ImportSettingsFileOptions* importOptions);
    [[nodiscard]] bool CookGltfToNvskelNativePath(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
        SkeletalCookResult& outResult, Core::Container::AnsiString& error,
        const Core::AssetImport::ImportSettingsFileOptions* importOptions = nullptr,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions = nullptr,
        SkeletalCookDiagnostics* outDiagnostics = nullptr,
        const ClipOptimizeCookOptions* clipOptimize = nullptr);

    // BVH 適用後にクリップを最適化する呼び出し。既存の引数数の呼び出しも保持する。
    [[nodiscard]] bool CookGltfWithBvhToNvskelNativePath(
        const uint8_t* sourceBytes, size_t sourceSize, Core::Container::AnsiStringView format,
        const std::filesystem::path& sourcePath, const SkeletalBvhCookRequest& request,
        SkeletalBvhCookResult& outResult, Core::Container::AnsiString& error,
        const Core::AssetImport::ImportSettingsFileOptions* importOptions,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions,
        const ClipOptimizeCookOptions* clipOptimize);
} // namespace NorvesLib::Tools::AssetCook
