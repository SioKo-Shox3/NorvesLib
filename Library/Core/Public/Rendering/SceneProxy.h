#pragma once

#include "RenderTypes.h"
#include "HighlightTag.h"
#include "Rendering/ImpostorMath.h"
#include "Rendering/PostProcessProfile.h"
#include "MeshTypes.h"
#include "MaterialTypes.h"
#include "SkinnedMeshTypes.h"
#include "MegaGeometry/MegaGeometryTypes.h"
#include "DDGIVolume.h"
#include "SkyAtmosphere.h"
#include "CloudShadow.h"
#include "SunShadowParameters.h"
#include "ViewClearance.h"
#include "VolumetricFog.h"
#include "PaleFlatShading.h"
#include "AccessibilityRenderSettings.h"
#include "Wind.h"
#include "RainModel.h"
#include "EnvironmentParameters.h"
#include "SkyOcclusion.h"
#include "FoliageTypes.h"
#include "RibbonTrailTypes.h"
#include "DecalTypes.h"
#include "Rendering/GpuParticle/GpuParticleFrame.h"
#include "RenderExtension/RenderExtensionData.h"
#include "DistortionTypes.h"
#include "AutoExposure.h"
#include "Container/Containers.h"
#include "Math/Matrix4x4.h"
#include "Math/MatrixUtils.h"
#include "Math/Vector2.h"
#include "Math/Vector4.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{


    // ========================================
    // MeshProxy
    // ========================================

    /**
     * @brief メッシュのLODの鎖にある段1以降のデータ。
     */
    struct MeshLODChainLevel
    {
        MeshDataHandle MeshHandle; // この段のメッシュ
        Container::FixedArray<SubMeshRange, MAX_MATERIAL_SLOTS> SubMeshes; // この段のサブメッシュ範囲
        uint32_t SubMeshCount = 0;
    };

    /**
     * @brief 描画用メッシュプロキシ
     *
     * GameThreadからRenderThreadへ渡される描画に必要な最小限の情報。
     * MeshComponentから同期され、RenderThreadで読み取られます。
     *
     * このデータはフレームごとにコピーされ、Triple Bufferingにより
     * GameThreadとRenderThreadが独立して動作できます。
     */
    struct MeshProxy
    {
        // ========================================
        // 識別子
        // ========================================

        uint64_t ObjectId = 0;    // 所属するObjectのID
        uint64_t ComponentId = 0; // MeshComponentのID
        uint32_t SortKey = 0;     // ソート用キー

        // ========================================
        // メッシュデータ参照
        // ========================================

        MeshDataHandle MeshHandle; // メッシュデータへのハンドル
        // MeshHandle・SubMeshes が表す段。SceneView が段を差し替えた1フレームの写しでは選んだ段。
        uint8_t LODLevel = 0;

        Container::FixedArray<SubMeshRange, MAX_MATERIAL_SLOTS> SubMeshes;
        uint32_t SubMeshCount = 0;

        // 段1～3。段0は MeshHandle・SubMeshes・SubMeshCount に入る。
        Container::FixedArray<MeshLODChainLevel, MAX_MESH_LOD_LEVELS - 1> LODChain;
        // 境界球の画面の大きさに対する段ごとのしきい値。
        Container::FixedArray<float, MAX_MESH_LOD_LEVELS> LODScreenSizeThresholds =
            Container::FixedArray<float, MAX_MESH_LOD_LEVELS>(0.0f);
        uint8_t LODLevelCount = 1; // 段0を含む段数。1ならLODなし。
        int8_t ForcedLODLevel = -1; // -1は自動、0以上はその段に固定。
        // SceneView が前のフレームに選んだ段。proxy の内容ではないため hash に含めない。
        uint8_t LODSelectionState = 0;
        // SceneView が持つ段の遷移の状態。proxy の内容ではないため hash に含めない。
        LODCrossfadeState LODCrossfade;
        // このフレームに描く写しのフェードの値。SceneView が書く。hash に含めない。
        float LODCrossfadeValue = 0.0f;

        // ========================================
        // トランスフォーム
        // ========================================

        Math::Matrix4x4 WorldTransform;         // ワールド変換行列
        Math::Matrix4x4 PreviousWorldTransform; // 前フレームの変換行列（モーションブラー用）

        // ========================================
        // カリング用バウンディング
        // ========================================

        BoundingSphere WorldBounds; // ワールド空間でのバウンディングスフィア

        // ========================================
        // マテリアル
        // ========================================

        Container::FixedArray<MaterialHandle, MAX_MATERIAL_SLOTS> Materials =
            Container::FixedArray<MaterialHandle, MAX_MATERIAL_SLOTS>(MaterialHandle::Invalid());
        Container::FixedArray<BlendMode, MAX_MATERIAL_SLOTS> MaterialBlendModes =
            Container::FixedArray<BlendMode, MAX_MATERIAL_SLOTS>(BlendMode::Opaque);
        uint32_t MaterialCount = 0;
        float SortDepth = 0.0f;

        // マテリアルインスタンスオーバーライド（オプション）
        // パフォーマンスのため、オーバーライドがある場合のみ使用
        bool bHasMaterialOverrides = false;

        // ========================================
        // 描画フラグ
        // ========================================

        bool bVisible = true;                       // 描画するか
        bool bCastShadow = true;                    // シャドウを落とすか
        HighlightTag Highlight = HighlightTag::None; // 輪郭で強調する分類。None は強調しない。
        // 空の遮蔽のマップ（樹冠だけの組）が光線の代わりに遮蔽を受け持つ物か。
        // 影を落とす物はTLASへinstance mask 0x04で入り、DDGI・RTGIの光線に当たらない。
        bool bSkyMapProxy = false;
        bool bReceiveShadow = true;                 // シャドウを受けるか
        bool bAffectDynamicIndirectLighting = true; // 動的間接光の影響を受けるか
        bool bAffectDistanceFieldLighting = false;  // ディスタンスフィールドライティング

        RenderLayer LayerMask = RenderLayer::Default; // レンダーレイヤーマスク

        // ========================================
        // カスタムデータ
        // ========================================

        float CustomData[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // シェーダーに渡すカスタムデータ
        float ShadingParams[4] = {-1.0f, -1.0f, -1.0f, -1.0f};

        // ========================================
        // ユーティリティ
        // ========================================

        /**
         * @brief プロキシが有効かどうか
         */
        bool IsValid() const
        {
            return MeshHandle.IsValid() && bVisible;
        }

        /**
         * @brief マテリアルを設定
         * @param index スロットインデックス
         * @param material マテリアルハンドル
         */
        void SetMaterial(uint32_t index, MaterialHandle material)
        {
            if (index < MAX_MATERIAL_SLOTS)
            {
                Materials[index] = material;
                if (index >= MaterialCount)
                {
                    MaterialCount = index + 1;
                }
            }
        }

        /**
         * @brief ワールドバウンディングスフィアを更新
         * @param localBounds ローカル空間のバウンディングスフィア
         */
        void UpdateWorldBounds(const BoundingSphere &localBounds)
        {
            // 簡易的な変換（スケールを考慮）
            // より正確にはワールド行列でバウンディングボックスを変換すべき
            const Math::Vector3 translation = WorldTransform.GetTranslationRow();
            WorldBounds.CenterX = translation.x + localBounds.CenterX;
            WorldBounds.CenterY = translation.y + localBounds.CenterY;
            WorldBounds.CenterZ = translation.z + localBounds.CenterZ;

            // スケールの概算（最大成分を使用）
            const Math::Vector3 scale = Math::MatrixUtils::ExtractScale(WorldTransform);
            float maxScale = scale.x > scale.y ? (scale.x > scale.z ? scale.x : scale.z)
                                               : (scale.y > scale.z ? scale.y : scale.z);
            WorldBounds.Radius = localBounds.Radius * maxScale;
        }

        /**
         * @brief ソートキーを計算
         * @param cameraPosition カメラ位置
         * @param blendMode ブレンドモード
         */
        void CalculateSortKey(float cameraX, float cameraY, float cameraZ, BlendMode blendMode)
        {
            const uint32_t blendBits =
                (blendMode == BlendMode::Opaque || blendMode == BlendMode::Masked) ? 0u : (1u << 31);

            // 距離を16ビットに圧縮
            float dx = WorldBounds.CenterX - cameraX;
            float dy = WorldBounds.CenterY - cameraY;
            float dz = WorldBounds.CenterZ - cameraZ;
            float distSq = dx * dx + dy * dy + dz * dz;

            uint32_t distBits = static_cast<uint32_t>(distSq) & 0x7FFFFFFF;

            SortKey = blendBits | distBits;
        }
    };

    // ========================================
    // MegaGeometryProxy
    // ========================================

    /**
     * @brief 描画用MegaGeometryプロキシ
     *
     * World/Component 系から MegaGeometryPass に渡す最小限のインスタンス情報。
         */
    /// 散布（MegaGeometryScatterComponent）の軽い行の proxy の鍵の印。Object の ObjectId（小さい通し番号）と重ならない bit を立てる。
    /// 最上位 bit は描画側が ObjectId の無いインスタンスの鍵に使うので避ける
    inline constexpr uint64_t kMegaScatterProxyKeyBit = 1ull << 62;

    /// 散布の軽い行の proxy の鍵: 印 | 散布の番号（30 bit）| 入力の番号（32 bit）
    inline constexpr uint64_t MakeMegaScatterProxyKey(uint32_t batchId, uint32_t inputIndex)
    {
        return kMegaScatterProxyKeyBit | (static_cast<uint64_t>(batchId & 0x3FFFFFFFu) << 32) | inputIndex;
    }

    /// 散布の軽い行の proxy の鍵か（持ち主は散布で、World の行の走査では外さない）
    inline constexpr bool IsMegaScatterProxyKey(uint64_t objectId)
    {
        return (objectId & (kMegaScatterProxyKeyBit | (1ull << 63))) == kMegaScatterProxyKeyBit;
    }

    struct MegaGeometryProxy
    {
        uint64_t ObjectId = 0;
        uint64_t ComponentId = 0;

        MegaGeometry::MegaMeshHandle MegaMeshHandle;

        Math::Matrix4x4 WorldTransform;
        // 直前のゲームのフレームの変換（velocity 用）。無ければ WorldTransform と同じ。
        Math::Matrix4x4 PreviousWorldTransform;
        BoundingSphere WorldBounds;

        bool bVisible = true;
        bool bCastShadow = true;
        bool bRayTracing = true; // TLAS の選択に入れるか
        // 空の遮蔽のマップ（樹冠だけの組）が光線の代わりに遮蔽を受け持つ物か。
        // 影を落とす物はTLASへinstance mask 0x04で入り、DDGI・RTGIの光線に当たらない。
        bool bSkyMapProxy = false;
        RenderLayer LayerMask = RenderLayer::Default;
        HighlightTag Highlight = HighlightTag::None; // 輪郭で強調する分類。None は強調しない。

        /// 散布の 1 本ごとの色味（RGBA8。白は色を変えない）。1 本ずつの MegaGeometryComponent は既定のまま
        uint32_t Tint = 0xFFFFFFFFu;
        /// 散布の 1 本ごとの個体差の種。1 本ずつの MegaGeometryComponent は既定のまま
        uint32_t VariationSeed = 0;

        // 行の席（EcsGpuSceneSlot の値 = 席の番号 + 1。0 は席なし）。World が公開するときに書く。
        // 値の比較や hash には含めない（席は行の寿命で決まり、proxy の内容ではない）
        uint32_t SceneSlot = 0;

        // SceneView がインポスターへ切り替えた元を抑える印。World が公開する proxy では常に false。
        // proxy の内容ではないため hash に含めない。
        bool bHiddenByImpostor = false;
        // SceneView がインポスターとの遷移中に書くフェードの値。World が公開する proxy では常に0。
        // proxy の内容ではないため hash に含めない。
        float LODCrossfadeValue = 0.0f;

        bool IsValid() const
        {
            return MegaMeshHandle.IsValid() && bVisible && !bHiddenByImpostor;
        }

        bool IsHighlighted() const
        {
            return IsValid() && SanitizeHighlightTag(Highlight) != HighlightTag::None;
        }
    };

    // ========================================
    // BoardProxy
    // ========================================

    struct BoardProxy
    {
        uint64_t ObjectId = 0;
        uint64_t ComponentId = 0;
        uint64_t SortKey = 0;
        uint32_t LayerPriority = 0;
        uint32_t OrderInLayer = 0;

        TextureHandle Texture = TextureHandle::Invalid();

        Math::Matrix4x4 WorldTransform;
        Math::Matrix4x4 PreviousWorldTransform;
        BoundingSphere WorldBounds;

        RenderLayer LayerMask = RenderLayer::UI;
        BoardSpace Space = BoardSpace::ScreenSpace;
        BoardRenderSubtype RenderSubtype = BoardRenderSubtype::Standard;
        BlendMode BlendModeProp = BlendMode::Translucent;
        float SortDepth = 0.0f;
        uint64_t SourceMeshComponentId = 0;
        float LODSwitchDistance = 0.0f;
        // インポスターへ切り替える画面の大きさのしきい値。0なら LODSwitchDistance を使う。
        float LODSwitchScreenSize = 0.0f;
        // SceneView が前のフレームに選んだ段（0は元のメッシュ、1はインポスター）。hash には含めない。
        uint8_t LODSelectionState = 0;
        // SceneView が持つ遷移の状態。0は元のメッシュ、1はインポスター。hash に含めない。
        LODCrossfadeState LODCrossfade;
        // このフレームに描く写しのフェードの値。SceneView が書く。hash に含めない。
        float LODCrossfadeValue = 0.0f;
        uint32_t ImpostorCellResolution = 0;
        uint32_t ImpostorAxisCellCountX = 0;
        uint32_t ImpostorAxisCellCountY = 0;
        uint32_t ImpostorAtlasWidth = 0;
        uint32_t ImpostorAtlasHeight = 0;
        /// インポスターのオブジェクト空間法線。無効なら GBuffer パスが既定値を使う。
        TextureHandle ImpostorNormalTexture = TextureHandle::Invalid();
        /// インポスターの ORM。無効なら GBuffer パスが既定値を使う。
        TextureHandle ImpostorOrmTexture = TextureHandle::Invalid();
        /// インポスターの深度。無効なら GBuffer パスが既定値を使う。
        TextureHandle ImpostorDepthTexture = TextureHandle::Invalid();
        /// 焼きの ImpostorBakeMetadata::Layout が表す八面体の配置。
        ImpostorOctahedralLayout ImpostorLayout = ImpostorOctahedralLayout::HemiOctahedral;
        Math::Vector4 Tint = Math::Vector4(1.0f, 1.0f, 1.0f, 0.75f);
        bool bFlipX = false;
        bool bFlipY = false;
        Math::Vector2 Pivot = Math::Vector2(0.0f, 0.0f);
        Math::Vector2 SizePx = Math::Vector2(0.0f, 0.0f);
        Math::Vector2 SizeWorld = Math::Vector2(0.0f, 0.0f);
        Math::Vector4 UVRect = Math::Vector4(0.0f, 0.0f, 1.0f, 1.0f);
        /// Canvas の板だけが使うテクスチャの引き方。
        BoardSampler Sampler = BoardSampler::Point;
        /// Canvas の板だけが使うフラグメントシェーダーの種類。
        BoardShaderKind ShaderKind = BoardShaderKind::Standard;
        /// Canvas の板だけが使う、シェーダーの種類に応じた板ごとの値。
        Math::Vector4 ShaderParams = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
        /// Canvas の板だけが使う、元の板の中で描く範囲。x,y は起点、z,w は幅と高さで、板の中の UV は左下が 0。
        /// 円弧と円マスクのシェーダーはこの範囲の UV で元の円を測る。既定は板の全体。
        Math::Vector4 LocalUVRect = Math::Vector4(0.0f, 0.0f, 1.0f, 1.0f);

        bool bVisible = true;

        // GPU の粒と同じ規則でコマを選ぶため、経過時間と寿命を秒で渡す。
        uint32_t FlipbookIndex = kInvalidParticleFlipbook;
        float FlipbookAge = 0.0f;
        float FlipbookLifetime = 0.0f;

        static constexpr uint64_t ComputeSortKey(uint32_t layerPriority, uint32_t orderInLayer)
        {
            return (static_cast<uint64_t>(layerPriority) << 32u) |
                   static_cast<uint64_t>(orderInLayer);
        }

        bool IsValid() const
        {
            return ComponentId != 0 && bVisible;
        }
    };

    // ========================================
    // LightProxy
    // ========================================

    /**
     * @brief 描画用ライトプロキシ
     *
     * GameThreadからRenderThreadへ渡されるライト情報
     */
    struct LightProxy
    {
        uint64_t LightId = 0;

        LightType Type = LightType::Directional;

        // 位置/方向
        float PositionX = 0.0f, PositionY = 0.0f, PositionZ = 0.0f;
        float DirectionX = 0.0f, DirectionY = -1.0f, DirectionZ = 0.0f;

        // 色と強度
        float ColorR = 1.0f, ColorG = 1.0f, ColorB = 1.0f;
        union
        {
            float CanonicalIntensity = 1.0f;
            float Intensity;
        };

        // 減衰
        float Range = 10.0f;
        float AttenuationConstant = 1.0f;
        float AttenuationLinear = 0.09f;
        float AttenuationQuadratic = 0.032f;

        // スポットライト（half-angleの余弦値）
        float InnerConeAngle = 0.976296f;
        float OuterConeAngle = 0.953717f;

        // シャドウ
        bool bCastShadows = false;
        float ShadowBias = 0.005f;
        uint32_t ShadowMapResolution = 1024;

        // 可視性
        bool bVisible = true;
        RenderLayer AffectedLayers = RenderLayer::All;

        bool IsValid() const
        {
            return bVisible && CanonicalIntensity > 0.0f;
        }
    };

    // ========================================
    // CameraProxy
    // ========================================

    /**
     * @brief カメラの露出の決め方
     *
     * Manual は絞り・シャッター速度・ISO・露出補正から露出を決める。
     * Auto は RenderThread が前のフレームまでの SceneColor の輝度から求めた EV100 で露出を決める
     * （測定が無い間は Manual と同じ値を使う）。
     */
    enum class CameraExposureMode : uint8_t
    {
        Manual,
        Auto
    };

    /**
     * @brief カメラのアンチエイリアスの方式
     *
     * FXAA はトーンマップ後の画像の輪郭をぼかす（既定）。TemporalAA は投影へサブピクセルのジッタを掛け、
     * 前のフレームの履歴を velocity で再投影して混ぜる（TAA のパスを持つ View だけで働き、そのとき FXAA は外す）。
     */
    enum class CameraAntiAliasingMode : uint8_t
    {
        FXAA,
        TemporalAA
    };

    /**
     * @brief カメラごとに View の既定から差し替えるトーンマップ後のグレーディングとビネット
     *
     * 起動画面のように見た目を整えたいカメラだけが有効にし、検証シーンのカメラは既定（無効）のまま
     * View のトーンマップ・ビネットの設定を使う。値はどれも表示のリニア値（トーンマップ後）に掛かる。
     */
    struct CameraGradingOverride
    {
        bool bEnabled = false;
        /** @brief 表示の知覚的な値（2.2乗の逆）の上で、軸と0・1を動かさないS字のコントラスト（1で変えない） */
        float Contrast = 1.0f;
        /** @brief コントラストの軸（表示のリニア値。この明るさは変わらず、これより暗い所は暗く、明るい所は明るくなる） */
        float ContrastPivot = 0.18f;
        /** @brief 彩度（Rec.709の輝度との混ぜ具合。1で変えない） */
        float Saturation = 1.0f;
        /** @brief 輝度を保ってR・Bの倍率を変える色温度（-1〜+1、正で暖色。1あたりR・Bを±10%） */
        float Temperature = 0.0f;
        /** @brief ビネットの強さ（0で無効） */
        float VignetteIntensity = 0.0f;
        /** @brief ビネットが最も強くなる、画面中心からの距離（UVの単位） */
        float VignetteRadius = 0.8f;
        /** @brief ビネットが掛かり始める位置までの幅（Radius - Softness から暗くなり始める） */
        float VignetteSoftness = 0.5f;
    };

    /**
     * @brief カメラごとに View の既定から差し替えるトーンマップの曲線
     *
     * ViewDefault は View のトーンマップの設定（検証シーンの既定は ACES Filmic）を使う。
     * NeutralLinear は中間調まで線形で、明部だけを Khronos PBR Neutral と同じ式で色相を保って1へ圧縮する
     * （ToneMappingOperator::NeutralLinear と同じ。暗部を縮めない）。
     */
    enum class CameraToneMapCurve : uint8_t
    {
        ViewDefault,
        NeutralLinear
    };

    /**
     * @brief カメラごとのレンズの効果（色収差とレンズダート）
     *
     * 既定はどちらも0で無効。起動画面のように演出を足したいカメラだけが値を入れ、検証シーンのカメラは
     * 既定のまま結果を変えない。
     */
    struct CameraLensEffects
    {
        /**
         * @brief 放射方向の色収差の量（画面の左右の端での R・B のずれ、描画解像度の画素数。0で無効）
         *
         * ずれは画面中心からの距離に比例し、R は外へ・B は内へずれる。上限は16画素。
         */
        float ChromaticAberrationPixels = 0.0f;
        /** @brief ブルームに掛けるレンズダートの強さ（0で無効。ブルームのダートのしきい値を超えた分に掛かる） */
        float LensDirtIntensity = 0.0f;
    };

    /**
     * @brief カメラごとに掛けるグレーディング用の見た目の3D LUT
     *
     * トーンマップとグレーディングの後、ビネットの前に、表示の値を sRGB の符号化値の座標で引き、
     * 格子点の座標からの符号化値の差分を返す LUT（`Scripts/BakeLookLut.py` が焼く `NLUTLK02` 形式。
     * 恒等の LUT は差分が全て0で、出力を変えない）。既定（AssetPath が nullptr）は
     * 無効で、検証シーンのカメラは結果を変えない。ACES 2.0 SDR LUT の演算子（表示変換そのもの）には、
     * グレーディングと同じく掛けない。
     */
    struct CameraLookLut
    {
        /** @brief LUT ファイルの `Assets/` 相対のパス（文字列リテラルなど静的な寿命の文字列。nullptr で無効） */
        const char* AssetPath = nullptr;
        /** @brief LUT の結果と元の値の混ぜ具合（0〜1。0で無効、1で LUT の結果だけ） */
        float Intensity = 1.0f;
    };

    /** @brief 透視カメラの画角の指定方法。既定は垂直画角、Physical は焦点距離で指定する。 */
    enum class CameraLensMode : uint8_t
    {
        FieldOfView,
        Physical
    };

    /** @brief 描画の縦横比に合わせて撮像面の横幅・高さのどちらを保つか。既定の Fill は画像を満たす側を使う。 */
    enum class CameraGateFit : uint8_t
    {
        Horizontal,
        Vertical,
        Fill
    };

    /** @brief 透視カメラのレンズと撮像面。既定は垂直画角で指定する。 */
    struct CameraCinematicLens
    {
        /** @brief 焦点距離（mm）。既定の 0 は FieldOfView を使う。 */
        float FocalLengthMm = 0.0f;
        /** @brief 撮像面の幅（mm）。 */
        float SensorWidthMm = 36.0f;
        /** @brief 撮像面の高さ（mm）。画角の確定後は画像の縦に写る範囲の高さ。 */
        float SensorHeightMm = 24.0f;
        /** @brief 物理レンズの画角に使う撮像面の範囲の決め方。 */
        CameraGateFit GateFit = CameraGateFit::Fill;
        /** @brief ピントを近くに合わせるほど画角を狭める。既定は有効。 */
        bool bFocusBreathing = true;
    };

    /** @brief 絞り羽根の形とぼけの広がり。既定は円形。 */
    struct CameraCinematicBokeh
    {
        /** @brief 絞り羽根の枚数。0 は円板。 */
        uint32_t BladeCount = 0;
        /** @brief 絞り羽根の回転角（ラジアン）。 */
        float BladeRotationRad = 0.0f;
        /** @brief 画像の高さに対する錯乱円の最大半径の割合。既定 0.06。0 は従来の 16 画素。 */
        float MaxCocRadiusFraction = 0.06f;
    };

    /** @brief 動きぼけ用のシャッター。露出の計算は独立した ShutterSpeed を使う。 */
    struct CameraCinematicShutter
    {
        /** @brief シャッター角（度）。0 なら PT は ShutterSpeed、ラスタは MotionBlurSettings を使う。 */
        float ShutterAngleDegrees = 0.0f;
        /** @brief シャッター角の基準フレームレート（フレーム毎秒）。0 は実フレームの長さを使う。 */
        float VirtualFrameRate = 0.0f;
    };

    /** @brief レターボックスとフェードの設定。既定はどちらも無効。 */
    struct CameraCinematicFraming
    {
        /** @brief レターボックス適用後の画像の縦横比（幅 / 高さ）。 */
        float LetterboxAspect = 2.39f;
        /** @brief レターボックスの適用量（0〜1）。 */
        float LetterboxAmount = 0.0f;
        /** @brief フェード先の色（RGB）。既定は黒。 */
        float FadeColor[3] = {0.0f, 0.0f, 0.0f};
        /** @brief フェード先の色の混合割合（0〜1）。 */
        float FadeAmount = 0.0f;
    };

    /** @brief フレームごとに描画へ渡すレンズ・絞り羽根・シャッター・フレーミングの値。 */
    struct CameraCinematicProxy
    {
        CameraCinematicLens Lens;
        CameraCinematicBokeh Bokeh;
        CameraCinematicShutter Shutter;
        CameraCinematicFraming Framing;
    };

    /**
     * @brief 描画用カメラプロキシ
     */
    struct CameraProxy
    {
        uint64_t CameraId = 0;
        /**
         * @brief GameThread 側でカメラを識別する値（CameraComponent の ID など。0は不明）
         *
         * CameraId は RenderingCoordinator の登録の枠で、SetMainCamera へ別のカメラを渡しても変わらない。
         * TAA はこの値が替わったらカメラの切り替えとみなし、履歴を捨てる。
         */
        uint64_t SourceCameraId = 0;
        /**
         * @brief 連番のフレーム番号（0は連番でない）
         *
         * 0以外の同じ値の間、GameThreadは各パケットへ同じ前のカメラ・instance変換を書き
         * （ApplyPathTracingSequenceCarry）、パストレーサーの連番の経路は同じフレームとして累積し続ける。
         */
        uint64_t SequenceFrame = 0;
        /**
         * @brief カメラの不連続の通し番号（カットのたびに 1 増える。既定 0）
         *
         * 前のフレームのカメラ・TAA の履歴・パストレーサーの連番の前の値は、この値と SourceCameraId が前のフレームの
         * カメラと同じときだけ使う。1 フレームだけ立てる印ではなく通し番号なので、カットのパケットが描かれずに
         * 捨てられても、次に描くパケットで違いが分かる。規約は Docs/Architecture/CameraDiscontinuity.md。
         */
        uint32_t CutSerial = 0;

        // ビュー行列用
        float PositionX = 0.0f, PositionY = 0.0f, PositionZ = 0.0f;
        float ForwardX = 0.0f, ForwardY = 0.0f, ForwardZ = -1.0f;
        float UpX = 0.0f, UpY = 1.0f, UpZ = 0.0f;
        float RightX = 1.0f, RightY = 0.0f, RightZ = 0.0f;

        // プロジェクション
        ProjectionType Projection = ProjectionType::Perspective;
        float FieldOfView = 60.0f;
        float AspectRatio = 16.0f / 9.0f;
        float NearPlane = 0.1f;
        float FarPlane = 1000.0f;
        float OrthoWidth = 10.0f;
        float OrthoHeight = 10.0f;

        // ビューポート
        ViewportRect Viewport;

        // レンダリング設定
        RenderLayer CullingMask = RenderLayer::All;
        uint8_t RenderOrder = 0; // 複数カメラの描画順序

        // 物理露出 snapshot
        float Aperture = 4.0f;
        float ShutterSpeed = 1.0f / 60.0f;
        float FocusDistance = 0.0f; // ワールド単位m。0は従来のピンホール光線
        float ISO = 100.0f;
        float ExposureCompensation = 0.0f;
        float EV100 = 9.9068906f;
        float Exposure = 1.0f / 1152.0f;
        float PreExposure = 1.0f / 1152.0f;
        float InvPreExposure = 1152.0f;
        CameraExposureMode ExposureMode = CameraExposureMode::Manual;
        // 自動露出で、測光した明るさに応じて ExposureCompensation へ足す露出補正（既定は無効）
        AutoExposureCompensationCurve AutoExposureCurve;

        // アンチエイリアス
        CameraAntiAliasingMode AntiAliasing = CameraAntiAliasingMode::FXAA;
        // 投影後の NDC のずらし量（TAA のジッタ）。RenderThread が TAA を掛ける View の描画の間だけ、
        // カメラの複製へ書く。GameThread のカメラでは常に0。
        float ProjectionJitterNdcX = 0.0f;
        float ProjectionJitterNdcY = 0.0f;

        // トーンマップの曲線の差し替え（既定は View の設定のまま）
        CameraToneMapCurve ToneMapCurve = CameraToneMapCurve::ViewDefault;

        // トーンマップ後のグレーディングのコントラスト。負は View のトーンマップ設定の値を使う。
        float GradingContrast = -1.0f;

        // トーンマップ後のグレーディングとビネットの差し替え。有効なときは GradingContrast より優先する。
        CameraGradingOverride GradingOverride;

        // 色収差とレンズダート（既定は無効）
        CameraLensEffects LensEffects;

        // グレーディング用の見た目の3D LUT（既定は無効）
        CameraLookLut LookLut;

        // カメラ〜主人公の切り抜きと近接のフェード（既定は無効。CameraComponent が同じ Entity の
        // ViewClearanceComponent から埋める）。
        ViewClearanceParameters ViewClearance;

        // データ駆動のポストプロセスの値。既定は bValid=false で描画は従来の設定を使う。
        // FramePacket で値のままコピーする。LUT のパスは静的な寿命の文字列だけを借りる。
        PostProcessSettings PostProcess;
        // 物理レンズ（焦点距離・撮像面・ゲートフィット・ピント呼吸）、絞り羽根、動きぼけのシャッター角、フレーミングの値。
        // 既定値では従来と同じ描画になる。露出（Aperture・ShutterSpeed・ISO）の計算には使わない。
        // 物理レンズの垂直 FOV は ResolveCameraLens が描画の縦横比から確定する。
        CameraCinematicProxy Cinematic;

        bool IsValid() const
        {
            return Viewport.Width > 0.0f && Viewport.Height > 0.0f;
        }
    };

    /**
     * @brief シーンカラーへ掛けるプリエクスポージャを、描画パスで共通の範囲へ収めて返す。
     *
     * GBufferの発光の書き込みとLightingは、同じViewのカメラからこの値を求めて同じ倍率を使う。
     * カメラが無い・値が有限の正でないときは1。
     */
    inline float ResolveSceneColorPreExposure(const CameraProxy *camera)
    {
        if (camera == nullptr || !std::isfinite(camera->PreExposure) || camera->PreExposure <= 0.0f)
        {
            return 1.0f;
        }
        return std::clamp(camera->PreExposure, 1.0e-6f, 1.0e6f);
    }

    // ========================================
    // SceneProxy
    // ========================================

    /**
     * @brief シーン全体のプロキシ
     *
     * 1フレーム分のシーン情報をまとめた構造体
     */
    struct SceneProxy
    {
        // メインカメラ
        CameraProxy MainCamera;

        // 追加カメラ（マルチビュー用）
        Container::VariableArray<CameraProxy> AdditionalCameras;

        // メッシュプロキシリスト
        Container::VariableArray<MeshProxy> MeshProxies;

        // CPUスキニング結果の値スナップショット
        Container::VariableArray<SkinnedMeshProxy> SkinnedMeshProxies;

        // MegaGeometryプロキシリスト
        Container::VariableArray<MegaGeometryProxy> MegaGeometryProxies;

        // ライトプロキシリスト
        Container::VariableArray<LightProxy> LightProxies;

        // 環境設定
        float AmbientColorR = 0.1f, AmbientColorG = 0.1f, AmbientColorB = 0.1f;
        float AmbientIntensity = 1.0f;
        SkyAtmosphereParameters SkyAtmosphere;
        VolumetricFogParameters VolumetricFog;
        // PaleFlat の画素の見え方をフレームごとに値で保持する。
        PaleFlatParameters PaleFlat = MakeDefaultPaleFlatParameters();
        // 利用者の乗数。SceneRevision には含めない。
        AccessibilityRenderSettings Accessibility = MakeDefaultAccessibilityRenderSettings();
        // 世界で共通の風。SceneRevision には含めない。
        WindParameters Wind = MakeDefaultWindParameters();
        /**
         * @brief RenderThread が雨の写像の評価に使う調整の値。
         * 値が変わったときだけ新しい共有の値になり、パケットへはポインタだけを写す。
         * SceneRevision に入れない。
         */
        Container::TSharedPtr<const RainTuning> RainTuningSnapshot;
        // 天気と時刻の環境の値。SceneRevision には DiscontinuityId だけを含める。
        EnvironmentParameters Environment = MakeDefaultEnvironmentParameters();
        SkyOcclusionParameters SkyOcclusion = MakeDefaultSkyOcclusionParameters();
        Container::VariableArray<SkyOccluderProxy> SkyOccluders;
        // 楕円体の局所霧。スナップショットでカメラに近い順に最大 MaxLocalFogVolumes 個。SceneRevision には含めない。
        Container::VariableArray<LocalFogVolumeProxy> LocalFogVolumes;
        // 遮蔽物と値が変わったときだけ進む版。SceneRevision とは別で、RTGI の履歴を捨てない。
        uint64_t SkyOcclusionRevision = 0;
        // 空が無効なときの静的HDR環境（背景とIBL）の明るさの倍率（1で従来どおり。夜の環境光などに使う）
        float StaticEnvironmentIntensityScale = 1.0f;
        // 静的HDR環境の鏡面（IBLの前計算の値と背景）の放射輝度の上限（倍率を掛ける前のHDRの値。0は上限なし）。
        // 最大の成分が上限を超えた色は、色相を保ったまま上限まで縮める（夜の環境光に残った太陽の除去に使う）
        float StaticEnvironmentMaxRadiance = 0.0f;
        // 静的HDR環境を、全方向で同じ放射輝度（cd/m²、RGB）の一様な環境に差し替えるか（照明の尺度の検証用。空が無効なときだけ効き、
        // 背景・IBL・RTGI と DDGI の不交差がこの値になる。倍率と上限はそのまま掛かる）
        bool bStaticEnvironmentUniform = false;
        Math::Vector3 StaticEnvironmentUniformRadiance = Math::Vector3::Zero;
        // MaxDistance は太陽の影を受ける最大のカメラからの距離（m）。CSM の分割の奥と VSM のクリップマップの印付けの範囲に効く。
        // SplitLambda は CSM の分割に効く。MaxDistance と SplitLambda の 0 は ShadowMapPass の設定（既定 80 m・λ 0.5）のまま。
        // bEnabled=false は太陽の影を切り、AutoDisableBelowSunIlluminanceLux は空の太陽の地表照度が設定値未満なら影を省く（0 は自動停止しない）。
        // MaxShadowCasterTriangles は MegaGeometry 投影物 1 つの三角形数の上限（CSM・点光源キューブ、0 は上限なし）。
        SunShadowParameters SunShadow;
        // 検証用。false ならスキンの描画を主カメラの視錐台で省かない（既定 true）。
        bool bSkinnedViewCulling = true;
        // 不透明物に掛ける空気遠近（遠景の霞）。空が有効なときだけ VolumetricsPass が掛ける
        AerialPerspectiveParameters AerialPerspective;
        // 空に描く雲の層。空が有効なときだけ CloudLayerPass が描く
        CloudLayerParameters CloudLayer;
        // 雲の影の値。既定は無効で、SceneRevision には含めない。
        CloudShadowParameters CloudShadow;
        // 草・低木の株の束と風。FoliagePass が GBuffer へ描く
        FoliageScene Foliage;
        // このフレームの帯の頂点と描画範囲
        RibbonTrailScene RibbonTrails;
        // 箱で投影するデカールの一覧。DecalPass が GBuffer の色と法線へ描く
        DecalScene Decals;
        // GPU の実行先のエミッタの写し。GpuParticleSimulationPass が読む。毎フレーム入れ直し、SceneRevision には含めない。
        GpuParticleScene GpuParticles;

        /** @brief 拡張データの表。共有ポインタを写すだけで、変わらないフレームはデータの写しが 0。 */
        RenderExtensionDataSet Extensions;
        // 半透明の後のシーンの色をずらす歪みの源の一覧
        DistortionScene Distortions;

        // フォグ設定
        bool bFogEnabled = false;
        float FogColorR = 0.5f, FogColorG = 0.5f, FogColorB = 0.5f;
        float FogDensity = 0.01f;
        float FogStart = 10.0f;
        float FogEnd = 100.0f;
        DDGIVolumeParameters DDGIVolume;

        /**
         * @brief シーンをクリア
         */
        void Clear()
        {
            MeshProxies.clear();
            SkinnedMeshProxies.clear();
            MegaGeometryProxies.clear();
            LightProxies.clear();
            AdditionalCameras.clear();
            DDGIVolume = MakeDefaultDDGIVolumeParameters();
            SkyAtmosphere = SkyAtmosphereParameters{};
            VolumetricFog = MakeDefaultVolumetricFogParameters();
            PaleFlat = MakeDefaultPaleFlatParameters();
            Accessibility = MakeDefaultAccessibilityRenderSettings();
            Wind = MakeDefaultWindParameters();
            RainTuningSnapshot = nullptr;
            Environment = MakeDefaultEnvironmentParameters();
            SkyOcclusion = MakeDefaultSkyOcclusionParameters();
            SkyOccluders.clear();
            LocalFogVolumes.clear();
            SkyOcclusionRevision = 0;
            StaticEnvironmentIntensityScale = 1.0f;
            StaticEnvironmentMaxRadiance = 0.0f;
            bStaticEnvironmentUniform = false;
            StaticEnvironmentUniformRadiance = Math::Vector3::Zero;
            SunShadow = SunShadowParameters{};
            bSkinnedViewCulling = true;
            AerialPerspective = AerialPerspectiveParameters{};
            CloudLayer = CloudLayerParameters{};
            CloudShadow = CloudShadowParameters{};
            Foliage = FoliageScene{};
            RibbonTrails.Clear();
            Decals = DecalScene{};
            GpuParticles.Clear();
            Extensions.clear();
            Distortions = DistortionScene{};
        }

        void SetDDGIVolumeParameters(const DDGIVolumeParameters& parameters)
        {
            DDGIVolume = SanitizeDDGIVolumeParameters(parameters);
        }

        void SetVolumetricFogParameters(const VolumetricFogParameters& parameters)
        {
            VolumetricFog = SanitizeVolumetricFogParameters(parameters);
        }

        void SetPaleFlatParameters(const PaleFlatParameters& parameters)
        {
            PaleFlat = SanitizePaleFlatParameters(parameters);
        }

        void SetAccessibilityRenderSettings(const AccessibilityRenderSettings& settings)
        {
            Accessibility = SanitizeAccessibilityRenderSettings(settings);
        }

        void SetWindParameters(const WindParameters& parameters)
        {
            Wind = SanitizeWindParameters(parameters);
        }

        void SetEnvironmentParameters(const EnvironmentParameters& parameters)
        {
            Environment = SanitizeEnvironmentParameters(parameters);
        }

        void SetSkyOcclusionParameters(const SkyOcclusionParameters& parameters)
        {
            SkyOcclusion = SanitizeSkyOcclusionParameters(parameters);
        }

        /**
         * @brief メッシュプロキシを追加
         */
        void AddMeshProxy(const MeshProxy &proxy)
        {
            if (proxy.IsValid())
            {
                MeshProxies.push_back(proxy);
            }
        }

        /**
         * @brief ライトプロキシを追加
         */
        void AddLightProxy(const LightProxy &proxy)
        {
            if (proxy.IsValid())
            {
                LightProxies.push_back(proxy);
            }
        }

        /**
         * @brief MegaGeometryプロキシを追加
         */
        void AddMegaGeometryProxy(const MegaGeometryProxy &proxy)
        {
            if (proxy.IsValid())
            {
                MegaGeometryProxies.push_back(proxy);
            }
        }
    };

} // namespace NorvesLib::Core::Rendering
