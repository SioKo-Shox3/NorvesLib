// ---------------------------------------------------------------------------
// 地形の高さ場の登録と検索を、エンジンが所有するための仕組み。
// 地形 Component が高さ場を登録・解除し、Game とエンジンの部品が座標から引く。
// この仕組みの操作は GameThread で行い、並列に引くときは返された高さ場を共有する。
// ---------------------------------------------------------------------------
#pragma once

#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Math/Vector2.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/RenderExtension/RenderExtensionData.h"

#include <cstdint>
#include <limits>

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Core::Rendering::Terrain
{
    /// 地形全体の濡れ度を描画へ渡すフレームの値。
    struct TerrainWetnessRenderData
    {
        float Wetness = 0.0f;
    };

    inline constexpr RenderExtensionDataKey<TerrainWetnessRenderData> kTerrainWetnessRenderKey{
        Identity::Literal("TerrainWetness", sizeof("TerrainWetness") - 1)};

    /// 地形のスプラット配列と地図の外縁を描画へ渡す。
    struct TerrainPuddleRenderData
    {
        TextureHandle SplatArrayTexture;
        float SplatMinXZ[2] = {};
        float SplatMaxXZ[2] = {};
        bool bValid = false;
    };

    inline constexpr RenderExtensionDataKey<TerrainPuddleRenderData> kTerrainPuddleRenderKey{
        Identity::Literal("TerrainPuddle", sizeof("TerrainPuddle") - 1)};

    /// 地形の登録を識別する世代付きハンドル。
    struct TerrainHandle
    {
        static constexpr uint32_t InvalidIndex = std::numeric_limits<uint32_t>::max();

        uint32_t Index = InvalidIndex;
        uint32_t Generation = 0u;

        constexpr bool IsValid() const
        {
            return Index != InvalidIndex && Generation != 0u;
        }

        bool operator==(const TerrainHandle& other) const = default;
    };

    /// 地面の標本。
    struct GroundSample
    {
        bool bValid = false;
        float Height = 0.0f;
        /// 選んだ段の地面に残る三角形の面法線。既定は最細段（LOD0）。
        Math::Vector3 Normal = Math::Vector3(0.0f, 1.0f, 0.0f);
        /// 面法線と上方向のなす角（acos(Normal.y)）。
        float SlopeRadians = 0.0f;
        /// スプラットの重みが最大の層の番号。
        uint8_t SurfaceId = kInvalidTerrainSurfaceId;
        uint32_t TileId = kInvalidTerrainTileId;
        /// 開いた地表の穴の上では true。bValid は false で、Height は地表の穴が無いときの高さ。
        bool bHole = false;
    };

    /// 地面のレイの当たり。
    struct GroundHit
    {
        bool bValid = false;
        float Distance = 0.0f;
        Math::Vector3 Point;
        /// 原点が地表の下なら零ベクトル。
        Math::Vector3 Normal;
        uint8_t SurfaceId = kInvalidTerrainSurfaceId;
        uint32_t TileId = kInvalidTerrainTileId;
        TerrainHandle Terrain;
    };

    /// 地形 Component の登録を保持し、Game などに高さ場の共有参照を返す。
    /// 登録・解除・検索・資産と常駐の印の設定と取得・Clear は GameThread だけで行う。
    /// 返された高さ場は、登録を解除した後も共有参照を持つ間は並列に引ける。
    class TerrainSystem
    {
    public:
        /// 無効な高さ場、または引ける範囲がない格子は登録せず、無効なハンドルを返す。
        TerrainHandle RegisterTerrain(Container::TSharedPtr<const TerrainHeightField> field);

        /// 無効または解除済みのハンドルは何もしない。
        void UnregisterTerrain(TerrainHandle handle);

        /// GameThread で検索し、範囲が重なる場合は先に登録された高さ場を返す。
        Container::TSharedPtr<const TerrainHeightField> FindTerrain(float x, float z) const;

        /// 有効な登録の共有参照を返す。無効または解除済みなら空を返す。
        Container::TSharedPtr<const TerrainHeightField> GetTerrain(TerrainHandle handle) const;

        uint32_t GetTerrainCount() const;

        /// GameThread で地面を引く。範囲が重なる場合は先に登録された高さ場を選ぶ。
        /// 開いた地表の穴の上では Height と bHole だけを入れて false を返し、下の地形は探さない。
        /// 開いた地表の穴の辺や角に地面が残るときは、その地面の三角形から法線と傾きを求める。
        /// 地形がない、または高さが NaN なら outSample を既定値に戻して false を返す。
        bool SampleGround(float x, float z, GroundSample& outSample) const;

        /// GameThread で指定した段の地面を引く。登録順と失敗時の扱いは最細段と同じ。
        /// セルが開いた地表の穴を覆うときは、高さと法線を最細段で引く。
        bool SampleGround(float x, float z, GroundSample& outSample, uint32_t lod) const;

        /// GameThread で全登録の最近の当たりを引く。同距離なら先に登録された高さ場を選ぶ。
        /// 登録ごとに開いた地表の穴を通り抜ける。タイルの常駐の印は使わない。
        /// 当たりがなければ outHit を既定値に戻して false を返す。
        bool RaycastGround(const Math::Ray& ray, float maxDistance, GroundHit& outHit) const;

        /// GameThread で指定した段の最近の当たりを引く。登録順と失敗時の扱いは最細段と同じ。
        /// 開いた地表の穴を含むセルに達したら、その高さ場ではレイ全体を最細段で調べ直す。
        bool RaycastGround(const Math::Ray& ray, float maxDistance, GroundHit& outHit, uint32_t lod) const;

        /// GameThread で各位置の地面を SampleGround と同じ計算で引く。位置の y 成分を z として使う。
        /// 開いた地表の穴の上では Height と bHole だけを入れる。
        /// 短い方の長さまで処理し、outSamples の残りは既定値に戻す。
        void SampleGroundBatch(Container::Span<const Math::Vector2> positions,
                               Container::Span<GroundSample> outSamples) const;

        /// GameThread で登録ごとに地表の穴を開閉する。初めはすべて塞いでいる。無効な登録や存在しない番号なら false。
        /// 地形の部品が持つ地形では、蓋の表示も合わせるため TerrainComponent::SetHoleOpen から切り替える。
        bool SetHoleOpen(TerrainHandle handle, uint32_t holeId, bool bOpen);
        /// GameThread で指定した登録の地表の穴が開いているかを調べる。
        bool IsHoleOpen(TerrainHandle handle, uint32_t holeId) const;
        /// GameThread でこの高さ場の最初の登録から開閉の写しを得る。登録が無いか、すべて塞いでいれば空。
        /// 返した写しは、後で開閉を変えたり登録を解除したりしても変わらない。
        Container::TSharedPtr<const TerrainHoleStates> GetHoleStates(const TerrainHeightField& field) const;

        /// GameThread でタイルの常駐の印を設定する。既定は全タイル常駐。
        /// 番号は高さ場の GetTileId と共通で、世界の地形を 1 枚とみなし、登録したすべての高さ場に同じ印が効く。
        /// 印は SampleGround・RaycastGround・FindTerrain には影響せず、物理の地形コライダーが使う。
        void SetTileResident(uint32_t tileId, bool bResident);

        /// GameThread でタイルの常駐の印を調べる。
        bool IsTileResident(uint32_t tileId) const;

        /// GameThread で現在の常駐の印の写しを得る。全タイル常駐なら空を返す。
        /// 返した写しは後の設定変更や Clear によって変更されない。
        Container::TSharedPtr<const TerrainTileResidency> GetTileResidency() const;

        /// 地形 Component がクック済みの資産を読むための資産システムを保持する。
        void SetAssetSystem(Container::TSharedPtr<const Asset::AssetSystem> assetSystem);
        Container::TSharedPtr<const Asset::AssetSystem> GetAssetSystem() const;

        /// GameThread で濡れ度を設定する。0..1 へ丸め、有限でなければ 0 にする。
        /// GR49（天候）・GR53 が来るまでの受け口。地形全体で 1 つの値。
        void SetWetness(float wetness);

        /// 登録済み地形の水たまり地図を更新し、描画用の写しを公開する。
        void SetPuddleRenderData(TerrainHandle handle, const TerrainPuddleRenderData& data);

        /// GameThread で地形全体の濡れ度を取得する。
        float GetWetness() const;

        /// すべての登録を解除し、タイルの印を全常駐、濡れ度を 0 に戻す。資産システムの設定は保持する。
        void Clear();

    private:
        struct TerrainSlot
        {
            Container::TSharedPtr<const TerrainHeightField> Field;
            Container::TSharedPtr<const TerrainHoleStates> HoleStates;
            TerrainPuddleRenderData Puddle;
            uint32_t Generation = 1u;
            uint32_t Previous = TerrainHandle::InvalidIndex;
            uint32_t Next = TerrainHandle::InvalidIndex;
        };

        /// GameThread で登録順に範囲を検索し、共有参照を複製せずに最初の登録を借りる。
        const TerrainSlot* FindTerrainSlot(float x, float z) const;
        bool IsLiveHandle(TerrainHandle handle) const;
        void ReleaseSlot(uint32_t index);
        void PublishPuddleRenderData() const;

        Container::VariableArray<TerrainSlot> m_Slots;
        uint32_t m_FirstTerrain = TerrainHandle::InvalidIndex;
        uint32_t m_LastTerrain = TerrainHandle::InvalidIndex;
        uint32_t m_FirstFree = TerrainHandle::InvalidIndex;
        uint32_t m_TerrainCount = 0u;
        Container::TSharedPtr<const Asset::AssetSystem> m_AssetSystem;
        Container::TSharedPtr<const TerrainTileResidency> m_TileResidency;
        float m_Wetness = 0.0f;
    };
} // namespace NorvesLib::Core::Rendering::Terrain
