// 撮影の AOV（同じフレームの GBuffer の値とカメラ）から、メートルの深度・ビュー空間の法線・空のマスク・物の ID を作り、EXR と PNG に書き出す。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class JsonWriter;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Rendering
{
    struct AovObjectNameSnapshot;
    struct CapturedAov;
    struct FrameCaptureAovCamera;

    /** @brief RGB の 24bit と float32 の両方で正確に表せる物の ID の上限 */
    constexpr uint32_t AOV_OBJECT_ID_MAX = 0xFFFFFFu;

    /** @brief 物の ID を RGBA8 から取り出す式。JSON の encoding に書く。 */
    constexpr char AOV_OBJECT_ID_ENCODING[] = "id = r + 256 * g + 65536 * b, a = 255";

    /** @brief 物の ID の下位 24bit を R・G・B に下位バイトから詰め、A を 255 にする */
    void PackObjectIdRgba8(uint32_t id, uint8_t outRgba[4]);

    /** @brief R・G・B を下位バイトから読み、物の ID に戻す */
    uint32_t UnpackObjectIdRgba8(const uint8_t rgba[4]);

    /**
     * @brief 深度の PNG の写像（z = depth_z、zn = 近い側 m、zf = 遠い側 m。結果 d は [0,1] に切り、近い = 1 = 白）
     *
     *   Log:     d = 1 − log(z / zn) / log(zf / zn)
     *   Inverse: d = (1/z − 1/zf) / (1/zn − 1/zf)
     *   Linear:  d = 1 − (z − zn) / (zf − zn)
     * 空（z が有限の正でない）は 0 = 黒。16bit は lround(d × 65535)、8bit は lround(d × 255)。
     */
    enum class AovDepthPngMapping : uint8_t
    {
        Log,
        Inverse,
        Linear
    };

    /**
     * @brief AOV の書き出しの設定。起動引数または撮影セッションの計画から作る。
     *
     * 既定の写像と近遠（log・0.8 m・400 m）は、ControlNet へ渡す既存の深度の画像（対数・近い = 白）に合わせた値。
     */
    struct AovExportOptions
    {
        bool bDepthZ = false;
        bool bDepthDistance = false;
        bool bNormalView = false;
        bool bMask = false;
        AovDepthPngMapping DepthPngMapping = AovDepthPngMapping::Log;
        float DepthNearMeters = 0.8f;
        float DepthFarMeters = 400.0f;
        /** @brief 引数に不正な値があったら false（書き出しは失敗にして、打ち間違いを黙って通さない） */
        bool bValid = true;
        /** @brief object_id を頼んだら true（物の ID の RGBA8 PNG と結果の JSON に物の表を書く。all には含めない） */
        bool bObjectId = false;

        bool IsAnyRequested() const { return bDepthZ || bDepthDistance || bNormalView || bMask || bObjectId; }
    };

    /**
     * @brief --aov-export= / --depth-png-mapping= / --depth-near= / --depth-far= のどれかなら読んで true を返す。ほかの引数は false。
     *
     * --aov-export= はカンマ区切りで、複数回は足し合わせる。all は depth_z・depth_dist・normal_view・mask の 4 つ。
     * 物の ID は object_id を名指ししたときに書く。
     * --depth-png-mapping= は log・inverse・linear、--depth-near= と --depth-far= は有限の正の数（m）。
     * 値が不正ならログを出して options.bValid = false にする（true は返す）。
     * WriteAovExportFiles は、深度の PNG を書くときに 0 < near < far を確かめる。
     * 開発ビルドの機能で、開発ビルドでないときは何も読まず false を返す。
     */
    bool TryParseAovExportArgument(const Container::String& argument, AovExportOptions& options);

    /** @brief 写像の名前（"log" / "inverse" / "linear"） */
    const char* GetAovDepthPngMappingName(AovDepthPngMapping mapping);

    /** @brief z（m）を AovDepthPngMapping の式で 0〜1 へ写す。近い = 1。z が有限の正でなければ 0（空）。結果は [0,1] に切る */
    float MapDepthToPng(float depthZMeters, AovDepthPngMapping mapping, float nearMeters, float farMeters);

    /**
     * @brief AOV から作る 4 つの画像（行 0 が画像の上。空の画素は深度 0・マスク 0・法線 (0,0,0) で、非有限を入れない）
     *
     *   DepthZ        … Ids.a の物の画素のデバイス深度と画素中心の NDC を、撮影に使ったカメラ相対の
     *                   逆ビュー射影行列で戻した点 p の前方向の成分 dot(p, 前) m。
     *                   広い正射影で行列式の閾値により単位行列になる場合は、倍精度で求め直した逆行列を使う。
     *                   Geometry.w は描画と同じ逆ビュー射影行列で求める従来の PFM の深度。書き出しの深度は点 p から求める。
     *   DepthDistance … 同じ点 p の長さ |p| m（カメラ位置からの距離）。TAA のジッタと正射影の横のずれを含む。
     *                   復元できない物の画素があれば BuildAovExportImages は false を返す。
     *   Mask          … Ids.b が 1 の画素は物（1）、それ以外は空（0）。
     *   NormalView    … ビュー空間の法線（画素ごと xyz の 3 つ）。x はビュー行列の +x（normalize(cross(前, 上))、画面の右）、
     *                   y はビュー行列の +y、z はカメラへ向かう向き。aov.json の camera.right は CameraProxy の記録値で、
     *                   CameraComponent のカメラでは +x と逆向きのことがあるため、軸の計算には使わない。
     *                   ワールドの法線を単位長にして各軸との内積を取る。正面を向く面は (0,0,1)、長さ 0 の法線は (0,0,0)。
     */
    struct AovExportImages
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Container::VariableArray<float> DepthZ;
        Container::VariableArray<float> DepthDistance;
        Container::VariableArray<float> Mask;
        Container::VariableArray<float> NormalView;
    };

    /**
     * @brief GBuffer の値とカメラから AovExportImages を作る（ファイルは書かない）。
     * GBuffer の形が合わない、カメラが無効、物の画素で距離を復元できない、のいずれかで false を返す。
     */
    bool BuildAovExportImages(const CapturedAov& aov, AovExportImages& outImages);

    /**
     * @brief Ids.g から物の ID の画像を作る（行 0 が上）。物の画素で有効な整数の ID を持つときだけその値を使い、ほかは 0。
     * Ids の形が合わないか読み出しが無効なら false を返す。
     */
    bool BuildAovObjectIdImage(const CapturedAov& aov, Container::VariableArray<uint32_t>& outIds);

    /** @brief WriteAovExportFiles が書いたファイルのパス（書かなかったものは空） */
    struct AovExportFiles
    {
        Container::String DepthExr;
        Container::String NormalExr;
        Container::String Depth16Png;
        Container::String Depth8Png;
        Container::String Normal8Png;
        Container::String ObjectIdPng;
    };

    /**
     * @brief basePath（撮影の PNG の拡張子を除いた名前）の横へ、頼まれた項目の EXR と PNG を書く
     *
     *   <名前>.export.depth.exr   … depth_z・depth_dist・mask のどれかを頼んだとき。頼んだチャンネルだけ（Z = depth_z、
     *                               distance = depth_dist、mask = mask）。float32・ZIP
     *   <名前>.export.depth16.png … depth_z を頼んだとき。グレーの 16bit。depth_z を写像で 0〜1 にした値
     *   <名前>.export.depth8.png  … 同じ値のグレーの 8bit
     *   <名前>.export.normal.exr  … normal_view を頼んだとき。R・G・B = ビュー空間の法線の x・y・z。float32・ZIP
     *   <名前>.export.normal8.png … normal_view を頼んだとき。RGB の 8bit で各成分 lround(clamp(n × 0.5 + 0.5, 0, 1) × 255)（空は 128,128,128）
     *   <名前>.export.object_id.png … object_id を頼んだとき。物の ID を RGB に詰めた RGBA8
     * bValid が false、深度の PNG を書くときに近遠が有限で 0 < near < far を満たさない、画像が作れない、
     * どれか 1 つでも書けない、のいずれかで false。
     * 開発ビルドの機能で、開発ビルドでないときは何も書かず false を返す。
     */
    bool WriteAovExportFiles(const CapturedAov& aov, const Container::String& basePath,
                             const AovExportOptions& options, AovExportFiles& outFiles);

    /** @brief ゲームスレッドで、撮影の要求を受けた時点の World の ObjectId と名前を写す。 */
    Container::TSharedPtr<const AovObjectNameSnapshot> BuildAovObjectNameSnapshot();

    /** @brief 写した名前を、撮影の記録の ObjectIds と同じ並びで ObjectNames に載せる。 */
    void ApplyAovObjectNameSnapshot(const AovObjectNameSnapshot& snapshot, FrameCaptureAovCamera& camera);

    /**
     * @brief aov.json とセッションの manifest.json が同じ表を書くための関数。
     * 撮影の記録から ObjectId と名前を JSON の配列として outJson に足す。
     * 開発ビルドでないときは何も足さない。
     */
    void AppendAovObjectTableJson(const FrameCaptureAovCamera& camera, Container::VariableArray<char>& outJson);

    /**
     * @brief 物の表を配列として書く。key が nullptr ならルートまたは配列の要素に書く。
     *
     * 各要素に連番 id（1 始まり）、object_id、name（名前が無ければ null）を書く。
     * 散布の行では name を null にして scatter に batch と input を書く。
     */
    void WriteAovObjectTableJson(JsonWriter& writer, const char* key,
                                 const Container::VariableArray<uint64_t>& objectIds,
                                 const Container::VariableArray<Container::String>& objectNames);

    /**
     * @brief aov.json の export 節を outJson の後ろへ足す（先頭の ",\n" から節の閉じ括弧まで。末尾の改行と終端の NUL は付けない）
     *
     * 頼んだ項目・空の値・各項目の意味と単位・深度の PNG の写像（式・近遠）・書いたファイル（名前・形式・EXR のチャンネル）を書く。
     * 物の ID を頼んだときは撮影の記録から物の表と名前も書く。
     * 開発ビルドの機能で、開発ビルドでないときは何も足さない。
     */
    void AppendAovExportJson(const CapturedAov& aov, const AovExportOptions& options, const AovExportFiles& files,
                             Container::VariableArray<char>& outJson);
}
