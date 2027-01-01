// クック済み地形の高さ場と区画メッシュを所有し、層の表からスプラット材質を作って区画を配置する。
// 地形は BeginPlay ではなくパス設定後の最初の Tick で読むため、作成してから値を設定できる。
// 地表の穴に掛かる区画がある間は蓋を持ち、開閉に合わせて表示を切り替える。
// 流し込みを有効にすると、区画を 1 つずつ出し入れできる。
// World は保持せず、必要なときに持ち主から取得する。部品だけを外すときは、その場で区画の子とモデルを片付ける。
// 持ち主ごと外れるときは子を Inner の連鎖に任せ、モデルは EndPlay で返す。高さ場とテクスチャも EndPlay で返す。
#pragma once

#include "Component.h"
#include "Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Streaming/ITerrainTileSite.h"
#include "Vegetation/ProtectionMap.h"
#include "Vegetation/TrailField.h"

namespace NorvesLib::Core::Component
{
    class TerrainComponent : public Component
    {
        REFLECTION_CLASS(TerrainComponent, Component)

    public:
        TerrainComponent();
        explicit TerrainComponent(const FieldInitializer* initializer);
        explicit TerrainComponent(const IUnknown* sourceObject);
        ~TerrainComponent() override;

        void BeginPlay() override;
        void EndPlay() override;

        void SetTerrainPath(const Container::String& path) { getTerrainPath() = path; }
        Container::String GetTerrainPath() { return getTerrainPath(); }
        void SetLayerTablePath(const Container::String& path) { getLayerTablePath() = path; }
        Container::String GetLayerTablePath() { return getLayerTablePath(); }
        void SetTilePathPrefix(const Container::String& prefix) { getTilePathPrefix() = prefix; }
        Container::String GetTilePathPrefix() { return getTilePathPrefix(); }
        void SetBaseColor(float r, float g, float b)
        {
            getBaseColorR() = r;
            getBaseColorG() = g;
            getBaseColorB() = b;
        }
        void GetBaseColor(float& r, float& g, float& b)
        {
            r = getBaseColorR();
            g = getBaseColorG();
            b = getBaseColorB();
        }
        void SetRoughness(float roughness) { getRoughness() = roughness; }
        float GetRoughness() { return getRoughness(); }
        void SetCastShadow(bool bCast) { getbCastShadow() = bCast; }
        bool GetCastShadow() { return getbCastShadow(); }
        void SetTilesPerFrame(uint32_t count) { getTilesPerFrame() = count; }
        uint32_t GetTilesPerFrame() { return getTilesPerFrame(); }

        /// 地形を読む最初の Tick までに設定する。有効なら区画を自動で置かず、PlaceTileAt / RemoveTileAt で 1 つずつ出し入れする。
        void SetTileStreaming(bool bEnabled) { m_bTileStreaming = bEnabled; }
        bool IsTileStreaming() const { return m_bTileStreaming; }

        /// GameThread で地表の穴の当たり・地面の問い合わせと蓋の表示を切り替える。
        /// 物理の世界には区画の常駐の印と同じく、次に物理が形の写しを作るときに反映される。
        /// 開閉はシーンに保存せず、読み込むたびにすべて塞ぐ。読込み前・取り外し後・無い番号は偽。同じ状態の指定は真。
        bool SetHoleOpen(uint32_t holeId, bool bOpen);
        /// GameThread で地表の穴が開いているかを返す。読込み前・取り外し後・無い番号は偽。
        bool IsHoleOpen(uint32_t holeId) const;

        /// 以下の区画の操作・照会はすべて GameThread で行う。読込み前・範囲外の操作は何もしない。
        /// World の外や取り外し・終了の途中では配置できず、偽を返す。配置済みなら真。常駐の印は呼ぶ側が設定する。
        bool PlaceTileAt(uint32_t x, uint32_t z);
        /// World の外でも、持ち主の直下に残る区画の子を外し、子が見つからなくてもモデルを返す。
        void RemoveTileAt(uint32_t x, uint32_t z);
        bool IsTilePlacedAt(uint32_t x, uint32_t z) const;
        /// 行優先の番号。読込み前・範囲外は kInvalidTerrainTileId。
        uint32_t GetTileIdAt(uint32_t x, uint32_t z) const;
        /// 区画が実際に覆う升目の中心を境界と照合し、Z→X の順で返す。読込み前は空。
        void CollectTilesInBounds(const Streaming::StreamingBounds& bounds,
                                  Container::VariableArray<Streaming::TerrainTileCoordinate>& out) const;
        Streaming::ITerrainTileSite& GetTileSite() { return m_TileSite; }

        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> GetHeightField() const { return m_HeightField; }
        /// 読み込んだ近景と外周の XZ 範囲を返す。読込み前・失敗時は false を返し、出力を変えない。
        bool GetTerrainBoundsXZ(float& outMinX, float& outMinZ, float& outMaxX, float& outMaxZ) const;
        uint32_t GetPlacedTileCount() const { return m_PlacedTileCount; }
        uint32_t GetTileCount() const { return static_cast<uint32_t>(m_Tiles.size()); }
        /// 欠けた区画を含め、全区画の配置の試行が終わったかを返す。読込み前と読込み失敗時は偽。
        bool IsFullyPlaced() const { return m_TerrainHandle.IsValid() && m_NextTile == GetTileCount(); }

        PROPERTY(Container::String, TerrainPath)
        /// アセットの根 Assets/ からの層の表の道。
        PROPERTY(Container::String, LayerTablePath)
        PROPERTY(Container::String, TilePathPrefix)
        PROPERTY(float, BaseColorR)
        PROPERTY(float, BaseColorG)
        PROPERTY(float, BaseColorB)
        PROPERTY(float, Roughness)
        PROPERTY(bool, bCastShadow)
        PROPERTY(uint32_t, TilesPerFrame)

    protected:
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;

    private:
        class TileSite final : public Streaming::ITerrainTileSite
        {
        public:
            explicit TileSite(TerrainComponent* owner) : m_Owner(owner) {}
            Streaming::ETerrainTileSiteState GetSiteState() const override;
            void CollectTilesInBounds(const Streaming::StreamingBounds& bounds,
                                     Container::VariableArray<Streaming::TerrainTileCoordinate>& outTiles) const override;
            uint32_t GetTileId(const Streaming::TerrainTileCoordinate& tile) const override;
            bool PlaceTile(const Streaming::TerrainTileCoordinate& tile) override;
            void RemoveTile(const Streaming::TerrainTileCoordinate& tile) override;
            bool IsTilePlaced(const Streaming::TerrainTileCoordinate& tile) const override;

        private:
            TerrainComponent* m_Owner; // 非所有。所有者のメンバとして同じ寿命を持つ。
        };

        struct TileCoordinate
        {
            uint32_t X = 0;
            uint32_t Z = 0;
            bool bOuter = false;
        };

        struct OuterTerrainRegistration
        {
            Rendering::Terrain::TerrainHandle Handle;
            Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> HeightField;
        };

        struct SurfaceHoleLid
        {
            uint32_t HoleId = 0;
            Container::String LogicalPath;
            Container::VariableArray<uint32_t> TileIds;
        };

        struct PlacedTile
        {
            uint64_t ChildSerial = 0;
            Rendering::ModelHandle Model;
            bool bPlaced = false;
        };

        void SetDefaults();
        bool LoadTerrain();
        void BuildSurfaceHoleLids();
        bool CanAccessSurfaceHoles() const;
        void DetachProtectionAndTrailBase();
        void LoadSplatMaterial(const Rendering::Terrain::TerrainHeightField& heightField, bool bNeedsOuterMaterial);
        void ReleaseSplatTextures();
        void ReleaseOuterTerrains();
        void PlacePendingTiles();
        /// record は m_Tiles と同じ並びの配置の記録の番号（近景は行優先の番号、外周はその後ろ）。
        bool PlaceTile(const TileCoordinate& tile, uint32_t record);
        bool PlaceMesh(size_t record, const Container::String& logicalPath);
        Entity* FindTileChild(uint64_t childSerial);
        void ReleaseTile(size_t record, bool bRemoveChild);
        void ReleaseAllTiles();

        // 保存するのは上の値だけ。以下の登録と所有物は BeginPlay / EndPlay の間だけ有効。
        Container::TSharedPtr<const Asset::AssetSystem> m_AssetSystem;
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> m_HeightField;
        Rendering::Terrain::TerrainHandle m_TerrainHandle;
        Vegetation::ProtectionMap* m_ProtectionMap = nullptr;
        Vegetation::ProtectionTerrainId m_ProtectionId = Vegetation::InvalidProtectionTerrainId;
        Vegetation::TrailField* m_TrailField = nullptr;
        Vegetation::TrailBaseId m_TrailBaseId = 0;
        Container::VariableArray<OuterTerrainRegistration> m_OuterTerrains;
        Rendering::Terrain::TerrainSystem* m_TerrainSystem = nullptr;
        Rendering::RenderResources* m_RenderResources = nullptr;
        bool m_bDetaching = false;
        bool m_bEndingPlay = false;
        bool m_bLoadFailed = false;
        bool m_bTileStreaming = false;
        TileSite m_TileSite{this};
        Container::VariableArray<TileCoordinate> m_Tiles;
        Container::VariableArray<SurfaceHoleLid> m_Lids;
        // 配置の記録は近景と外周（m_Tiles）の後ろに地表の穴の蓋（m_Lids）を並べ、区画だけを数える。
        // 子 Entity 自身の通し番号で区画と蓋の子を見分ける。ECS の行を作る前でも、別の World に移っても、
        // メッシュ部品を付け替えても、同じ子を指す。
        Container::VariableArray<PlacedTile> m_PlacedTiles;
        uint32_t m_TileCountX = 0;
        uint32_t m_TileCountZ = 0;
        uint32_t m_TileCells = 0;
        Rendering::MegaGeometry::MegaTerrainSplat m_Splat;
        float m_OuterBaseColor[3] = {};
        float m_OuterRoughness = 0.0f;
        bool m_bHasOuterMaterial = false;
        uint32_t m_NextTile = 0;
        uint32_t m_PlacedTileCount = 0;
    };
} // namespace NorvesLib::Core::Component
