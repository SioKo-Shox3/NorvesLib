#pragma once

// ---------------------------------------------------------------------------
// 地形の高さ場（seed と関数だけで決まる、手続き生成の高さ）
//
// クッカー（AssetCook の --generate terrain-tile:<x>,<z>）が地形のメッシュを焼くときと、Game が任意の (x,z) の
// 高さ・法線を引くとき（岩や建物を地面に据える・草を撒く）が、同じ関数を通る。どちらかだけ値を変えると、
// 焼いた地形と Game が引く高さが食い違う。
//
// 座標は m、+Y が上。高さ 0 が中央の盆地の床。形は中央の平らな盆地、その周りの砂丘となだらかな起伏、
// 輪の上に並ぶメサ（傾いた頂と切り立った崖の台地。縁は崩れ、浸食の切れ込みと途中の段を持つ）とその脇のビュート、
// 外周の稜線の 4 つを重ねて作る。
//
// もう 1 つの作り方は、実在の地形（DEM）を切り出した格子（Scripts/Terrain/CropDem.py が書く height.json と height.r32）
// から引く方法（LoadGrid）。格子の点をそのまま頂点にし、点の間は焼いたメッシュと同じ対角線（UsesMainDiagonal）で
// 升目を 2 つの三角形に分けて線形に補間する（元の値を越える補間はしない）。範囲の外は端を延ばさず kOutOfRangeHeight を返す。
// クッカーは --generate terrain-tile:dem:<x>,<z> で、この格子を kDemTileCells 升目ごとの区画に分けて焼く。
// 格子には造成（TerrainGrading。建物の足元と道だけを緩い平面へ寄せる）を掛けられる。造成は頂点の高さを置き換える規則なので、
// 焼いたメッシュと Game が引く高さは造成の後も一致する（荒野は WastelandTerrain::LoadDemGrid で前哨地の造成を掛けて読む）。
// cook 済みの NVTRN からも、全タイルの HGT0 をつないで同じ格子の高さ場を作れる。
// 高さはヘッダの写像と OriginY から復元し、共有辺の標本が一致することを確かめる。
// この格子も既存の対角線・補間・範囲外の規則をそのまま使う。
// ---------------------------------------------------------------------------

#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Math/GeometryTypes.h"

#include <cstdint>
#include <limits>

namespace NorvesLib::Core::Asset
{
    struct CookedTerrainData;
    struct CookedTerrainSurfaceHole;
}

namespace NorvesLib::Core::Rendering::Terrain
{

    /// 格子の升目 (column, row) を 2 つの三角形に分ける対角線の向き。true なら (column, row)〜(column + 1, row + 1)、
    /// false なら (column + 1, row)〜(column, row + 1)。隣り合う升目で交互に向きを変え、斜面の筋が一方向に揃わないようにする。
    /// 番号は全体の格子の番号（区画の中の番号ではない）。焼いたメッシュの三角形と、格子の高さ場の補間が同じ規則を使う
    inline constexpr bool UsesMainDiagonal(uint32_t column, uint32_t row)
    {
        return ((column + row) & 1u) == 0u;
    }

    /// 表面の層がない、または範囲外のときの番号
    inline constexpr uint8_t kInvalidTerrainSurfaceId = 0xFFu;
    /// タイルがない、または範囲外のときの番号
    inline constexpr uint32_t kInvalidTerrainTileId = 0xFFFFFFFFu;

    /// タイルの常駐の印。印の無いタイル番号（範囲外・無効な番号を含む）は常駐とみなす。
    class TerrainTileResidency
    {
    public:
        /// タイルが常駐しているかを返す
        bool IsResident(uint32_t tileId) const;
        /// タイルの常駐状態を設定する。無効な番号は無視する
        void SetResident(uint32_t tileId, bool bResident);
        /// 非常駐のタイルが 1 つも無いとき true
        bool IsAllResident() const;

    private:
        Container::VariableArray<uint64_t> m_NonResidentBits; // ビットが立っている番号が非常駐
        uint32_t m_NonResidentCount = 0;
    };

    /// 地表の穴が無いときの番号
    inline constexpr uint32_t kInvalidTerrainHoleId = 0u;

    /// 地表の穴の開閉。開けた番号だけが開いていて、ほかは塞いでいる。
    class TerrainHoleStates
    {
    public:
        bool IsOpen(uint32_t holeId) const;
        /// 無効な番号は無視する
        void SetOpen(uint32_t holeId, bool bOpen);
        bool IsAllClosed() const;

    private:
        Container::VariableArray<uint32_t> m_OpenIds; // 昇順
    };

    /// 格子の高さ場で範囲の外を引いたときの高さ（NaN。std::isnan で判定する）。法線は 3 成分とも NaN になる
    inline constexpr float kOutOfRangeHeight = std::numeric_limits<float>::quiet_NaN();

    /// 高さ場の形を決める値。同じ値なら、どの実行・どのプロセスでも同じ高さになる
    struct TerrainHeightFieldParams
    {
        /// 乱数の種（メサの配置・ノイズの位相・砂丘の向き）
        uint32_t Seed = 1u;
        /// 中央の平らな盆地の半径[m]（この内側は高さ 0）
        float BasinRadius = 100.0f;
        /// 盆地の縁から周りの起伏へ移る幅[m]
        float BasinBlend = 90.0f;
        /// 盆地の縁から稜線の麓まで、外へ向かってゆるく上がる高さ[m]（盆地をくぼみにする）
        float BowlHeight = 14.0f;
        /// なだらかな起伏（数百 m の波長）の振幅[m]
        float RollingAmplitude = 10.0f;
        /// 砂丘の波長[m]と振幅[m]
        float DuneWavelength = 70.0f;
        float DuneAmplitude = 5.0f;
        /// メサを並べる輪の内側・外側の半径[m]と、メサの数（各メサの脇に、種しだいで小さなビュートが 1 つ立つ）
        float MesaRingInner = 330.0f;
        float MesaRingOuter = 680.0f;
        uint32_t MesaCount = 7u;
        /// 外周の稜線が立ち上がり始める距離・頂に達する距離[m]（中心から。角は正方形に寄せて測る）
        float RidgeStart = 700.0f;
        float RidgeCrest = 920.0f;
        /// 稜線の高さ[m]（基準の高さと、尾根の凹凸の振幅）
        float RidgeHeight = 110.0f;
        float RidgeRoughness = 70.0f;
    };

    /// 段のセルが覆う頂点の高さの範囲
    struct TerrainHeightRange
    {
        float Min = 0.0f;
        float Max = 0.0f;
    };

    /// 高さ場の法線（単位ベクトル、+Y が上）
    struct TerrainNormal
    {
        float X = 0.0f;
        float Y = 1.0f;
        float Z = 0.0f;
    };

    /// 法線の種類。面法線と、格子の頂点の法線から補間する滑らかな法線
    enum class TerrainNormalKind : uint8_t
    {
        Face,
        Smooth
    };

    /// Raycast の当たり
    struct TerrainRayHit
    {
        /// 正規化した向きでの距離[m]
        float Distance = 0.0f;
        /// 当たった点（世界座標）
        Math::Vector3 Point;
        /// 当たった三角形の面法線（Y > 0）。原点が地表の下なら零ベクトル
        Math::Vector3 Normal;
        /// 当たったセルの最初の最細の升目の番号
        uint32_t Column = 0;
        uint32_t Row = 0;
    };

    /// 格子の高さ場の頂点の並び。頂点 (column, row) の位置は (FirstX + column × Spacing, FirstZ + row × Spacing)。
    /// 手続きの作り方では Columns・Rows が 0
    struct TerrainGridLayout
    {
        uint32_t Columns = 0;
        uint32_t Rows = 0;
        double FirstX = 0.0;
        double FirstZ = 0.0;
        double Spacing = 0.0;
    };

    /// CreateFromSamples に渡すスプラット。生成時に高さ場へコピーする
    struct TerrainSplatSamples
    {
        /// 層数（0..8）
        uint32_t LayerCount = 0;
        /// 頂点ごとに LayerCount バイト、行優先（Columns × Rows × LayerCount）
        Container::Span<const uint8_t> Weights;
        /// 層の名前（LayerCount 個）
        Container::Span<const Container::AnsiString> LayerNames;
    };

    /// 地形の頂点ごとの環境条件。各値は無次元で 0..1。ENV0 が無い場合は既定値を使う。
    struct TerrainEnvironmentSample
    {
        /// 流れの集積を対数で正規化した値。大きいほど水が集まる
        float FlowAccumulation = 0.0f;
        /// 日当たり。平地は 0.5
        float SunExposure = 0.5f;
        /// 風当たり。平地は 0.5
        float WindExposure = 0.5f;
        /// 土の深さ。平地は 0.5
        float SoilDepth = 0.5f;
    };

    /// 造成の範囲 1 つ（ワールドの X・Z に沿った箱）。箱の内側は造成の平面の高さにし、外側は箱からの距離 Blend[m] の間で
    /// 元の高さへ smoothstep で戻す（境で高さと傾きがつながる）。角の外は箱からの距離で測るので、境の形は箱の角を丸めた形になる
    struct TerrainGradePad
    {
        float CenterX = 0.0f;
        float CenterZ = 0.0f;
        float HalfX = 0.0f;
        float HalfZ = 0.0f;
        float Blend = 1.0f;
    };

    /// 格子の高さ場の造成（建物の足元と道だけを緩い平面へ寄せる）。平面は (OriginX, OriginZ) で高さ Height、
    /// X へ 1 m 進むごとに SlopeX、Z へ 1 m 進むごとに SlopeZ だけ変わる。範囲ごとの寄せる重み w（内側で 1）を
    /// 1 − Π(1 − w) でまとめ、高さを元の値から平面の値へその重みで寄せる（範囲が重なっても滑らかにつながる）
    struct TerrainGrading
    {
        float OriginX = 0.0f;
        float OriginZ = 0.0f;
        float Height = 0.0f;
        float SlopeX = 0.0f;
        float SlopeZ = 0.0f;
        Container::Span<const TerrainGradePad> Pads;
    };

    /// 高さ場。作った後は読み取りだけで、複数のスレッドから同時に引いてよい
    class TerrainHeightField
    {
    private:
        /// 格子の高さ場の中身（内部ヘッダにある）
        struct GridData;
        /// 格子の作り方を高さ場の生成関数の外から呼ばせないための印
        struct GridTag
        {
            explicit GridTag() = default;
        };

    public:
        static constexpr uint32_t kMaxMesas = 16u;
        /// 高さの段数。段 0〜3 の stride はそれぞれ 1 << lod
        static constexpr uint32_t kHeightLodCount = 4u;

        /// 手続きの作り方（seed と関数だけで決まる）
        explicit TerrainHeightField(const TerrainHeightFieldParams &params);

        /// 格子の作り方。高さ場の生成関数だけが呼ぶ
        TerrainHeightField(GridTag tag, Container::TSharedPtr<const GridData> grid);

        /// 切り出した格子（Scripts/Terrain/CropDem.py が書く height.json と、その中の file が指す float32 の格子）を読んで
        /// 高さ場を作る。descriptorPath はアセットの根（Assets/）からの道。格子のファイルは呼ぶたびに丸ごと読むので、
        /// 1 回だけ呼んで返った高さ場を共有する（共有した高さ場は複数のスレッドから同時に引いてよい）。
        /// 読めない・中身が約束と違うときは空を返し、outError に理由を書く。
        /// grading を渡すと、その範囲の頂点の高さを造成の後の値に置き換える（GetGridVertexHeight・SampleHeight・SampleNormal は
        /// 造成の後の高さを返し、GetGridBytes はファイルの中身のまま）
        static Container::TSharedPtr<const TerrainHeightField> LoadGrid(Container::AnsiStringView descriptorPath,
                                                                        Container::AnsiString &outError,
                                                                        const TerrainGrading *grading = nullptr);

        /// cook 済みの NVTRN の全タイルの HGT0 をつなぎ、OriginY を加えた世界座標の高さを持つ格子を作る。
        /// 既存の対角線・補間・範囲外の規則を使う。タイルの欠落・大きさの不一致・共有辺の標本の不一致などは
        /// 空を返して outError に理由を書き、成功時は outError を空にする。
        static Container::TSharedPtr<const TerrainHeightField> CreateFromCookedTerrain(const Asset::CookedTerrainData &terrain,
                                                                                       Container::AnsiString &outError);

        /// NVTRN の外周と穴の内側の近景標本をつなぎ、世界座標の高さを持つ全格子を作る。
        /// 不正な寸法や共有標本の不一致は空を返して outError に理由を書き、成功時は空にする。
        static Container::TSharedPtr<const TerrainHeightField> CreateOuterRingFromCookedTerrain(
            const Asset::CookedTerrainData& terrain, Container::AnsiString& outError);

        /// 外周を近景と升目が重ならない最大 4 本の帯に分ける。outStrips は毎回空にしてから格納する。
        /// 失敗時は false と理由を返し、成功時は outError を空にする。
        static bool CreateOuterRingStripsFromCookedTerrain(const Asset::CookedTerrainData& terrain,
            Container::VariableArray<Container::TSharedPtr<const TerrainHeightField>>& outStrips,
            Container::AnsiString& outError);

        /// 行優先の有限な高さの標本から格子を作る。Columns・Rows は 2 以上、Spacing は有限で正。
        /// splat は省略できる。tileCells が正なら両辺の升目数を割り切る必要がある。
        /// 不正な値なら空を返して outError に理由を書き、成功時は outError を空にする
        static Container::TSharedPtr<const TerrainHeightField> CreateFromSamples(const TerrainGridLayout& layout,
            Container::Span<const float> heights, const TerrainSplatSamples* splat, uint32_t tileCells,
            Container::AnsiString& outError);

        /// 地表の穴の層（HOL0）があるか。手続きで作った高さ場には無い
        bool HasSurfaceHoles() const;
        /// 高さ場が持つ地表の穴の表。番号の昇順で、層が無ければ空
        Container::Span<const Asset::CookedTerrainSurfaceHole> GetSurfaceHoles() const;
        /// 開閉にかかわらず最細の升目の番号を返す。地表の穴が無い場合や範囲外は 0
        uint32_t GetCellHoleId(uint32_t column, uint32_t row) const;
        /// 辺や角では、接する升目がすべて地表の穴なら SampleHeight が選ぶ升目の番号、それ以外は 0
        uint32_t GetHoleIdAt(float x, float z) const;
        /// 開閉にかかわらず地表の穴の番号があるか
        bool IsHoleCell(uint32_t column, uint32_t row) const;
        bool IsHoleAt(float x, float z) const;
        /// 地表の穴が開いているか。開閉の写しが無ければすべて塞いでいる
        bool IsOpenHoleCell(uint32_t column, uint32_t row, const TerrainHoleStates* states) const;
        /// 辺や角では、格子内で接する升目がすべて開いた地表の穴のときだけ true
        bool IsOpenHoleAt(float x, float z, const TerrainHoleStates* states) const;
        /// 指定した段のセルが開いた地表の穴を覆うか。段 0 は位置で判定し、段 3 を超えたら段 3 を使う
        bool HasOpenHoleInLodCell(float x, float z, uint32_t lod, const TerrainHoleStates* states) const;

        /// 最近の頂点で重みが最大の層。同点は小さい番号。範囲外・スプラット無しは無効な番号
        uint8_t SampleSurface(float x, float z) const;
        /// cook 済みの PDL0 を読み込んだ場合だけ true
        bool HasPuddlePotential() const;
        /// 最近の頂点の凹み度（0..1）。層が無い・手続きの作り方・範囲外は 0
        float SamplePuddlePotential(float x, float z) const;
        /// 頂点ごとに 1 バイトを持つ行優先の凹み度。格子の並びは GetGridLayout と同じ。
        /// 層が無い・手続きの作り方では空。返す範囲は高さ場が所有する
        Container::Span<const uint8_t> GetPuddlePotential() const;
        /// NVTRN の環境条件の層（ENV0）を読み込んだ場合だけ true
        bool HasEnvironment() const;
        /// 最も近い頂点の環境条件。層が無い場合、手続き生成の地形、範囲外では既定値を返す
        TerrainEnvironmentSample SampleEnvironment(float x, float z) const;
        /// 頂点ごとに流れの集積・日当たり・風当たり・土の深さの順に 4 バイト（RGBA）を持つ行優先の配列。
        /// 層が無ければ空。返す範囲は高さ場が所有する
        Container::Span<const uint8_t> GetEnvironment() const;
        /// スプラットの層数。手続きの作り方では 0
        uint32_t GetSplatLayerCount() const;
        /// スプラットの層の名前。範囲外は空
        Container::AnsiStringView GetSplatLayerName(uint32_t layer) const;
        /// 頂点ごとに層数バイトを持つ行優先の重み。格子の並びは GetGridLayout と同じ。
        /// スプラット無し・手続きの作り方では空。返す範囲は高さ場が所有する
        Container::Span<const uint8_t> GetSplatWeights() const;
        /// タイルの行優先の番号。外周は最後のタイルに含め、範囲外・タイル無しは無効な番号
        uint32_t GetTileId(float x, float z) const;
        /// 最細の升目の列・行からタイル番号を求めるため、座標の丸めの影響を受けない。
        /// 升目が範囲外の場合やタイルがない場合は kInvalidTerrainTileId を返す
        uint32_t GetCellTileId(uint32_t column, uint32_t row) const;

        /// 段 1〜3 のセルが覆う全頂点の高さの範囲。不正な段・セルや格子でない場合は false
        bool GetLodCellRange(uint32_t lod, uint32_t cellColumn, uint32_t cellRow, TerrainHeightRange& outRange) const;
        /// 段 1〜3 のセル数。不正な段や格子でない場合は 0
        uint32_t GetLodCellColumns(uint32_t lod) const;
        uint32_t GetLodCellRows(uint32_t lod) const;

        /// (x,z) の高さ[m]。格子の作り方で範囲の外なら kOutOfRangeHeight
        float SampleHeight(float x, float z) const;
        /// 指定した段の三角形で補間した高さ。段 0 と手続きの作り方は既存の高さと同じ。
        /// 段が範囲外なら段 3、格子の範囲外なら kOutOfRangeHeight
        float SampleHeight(float x, float z, uint32_t lod) const;

        /// (x,z) の法線。高さの中心差分（間隔 sampleSpacing[m]）から求める。格子の作り方では、差分の片側が範囲の外なら
        /// その側は (x,z) の高さを使う片側の差分にし、(x,z) が範囲の外なら 3 成分とも NaN
        TerrainNormal SampleNormal(float x, float z, float sampleSpacing = 0.5f) const;

        /// SampleHeight と同じ三角形を選ぶ。升目内の X・Z の比を fu・fv とすると、対角線上では
        /// 主対角が fu >= fv、副対角が fu + fv <= 1 の側を使う。
        /// Face は三角形ごとに一定で境界では不連続になり得る。Smooth は頂点ごとの中心差分（外周は片側差分）の
        /// 法線を重心座標で補間するため、三角形と升目の境界をまたいで連続する。
        /// 格子の範囲外は 3 成分とも NaN。手続きの作り方では種類によらず間隔 0.5 m の既存の法線を返す
        TerrainNormal SampleNormal(float x, float z, TerrainNormalKind kind) const;

        /// 最細段で、開いた地表の穴を除いて法線を求める。接する地面がなければ 3 成分とも NaN。
        /// Face は SampleHeight が選ぶ升目を優先し、そこが開いていれば行、列の順で最初に残る升目の面法線を返す。
        /// Smooth は地面に使われている格子の辺だけで頂点の高さの差を取り、片側だけ残る所では片側差分を使う。
        /// 開いた地表の穴がなければ SampleNormal(x, z, kind) と同じ。
        TerrainNormal SampleGroundNormal(float x, float z, TerrainNormalKind kind, const TerrainHoleStates* holes) const;

        /// 指定した段の法線。段 0 と手続きの作り方は既存の法線と同じ。
        /// 段 1〜3 は kind が Smooth でも三角形の面法線、段が範囲外なら段 3 を使う。
        /// 格子の範囲外は 3 成分とも NaN
        TerrainNormal SampleNormal(float x, float z, TerrainNormalKind kind, uint32_t lod) const;

        /// 格子の最細段と同じ三角形へレイを当て、maxDistance[m] 以内の最近点を返す。向きは内部で正規化する。
        /// 原点がフットプリント内で地表より下なら距離 0・零法線。手続きの作り方・零方向・不正な距離は false
        bool Raycast(const Math::Ray& ray, float maxDistance, TerrainRayHit& outHit) const;
        /// 指定した段の三角形へレイを当てる。範囲外の段は段 3、非常駐のセルは地表がないものとして扱う。
        /// 粗いセルの常駐はその最初の最細の升目が属するタイルで決める。タイルの無い格子では常駐の印を無視する。
        /// 開いた地表の穴を含むセルに達したら、レイ全体を最細段で調べ直し、開いた升目を飛ばす。
        /// 始点が地表より下でも、選んだセルが非常駐なら地中とはみなさない。最細段では始点に接する
        /// 常駐かつ開いていない升目があるときだけ距離 0 で当たり、その升目の列と行を返す。
        /// レイ・重なり・掃引のいずれも holes が nullptr なら地表の穴はすべて塞がっているものとする。
        bool Raycast(const Math::Ray& ray, float maxDistance, TerrainRayHit& outHit, uint32_t lod,
            const TerrainTileResidency* residency = nullptr, const TerrainHoleStates* holes = nullptr) const;

        /// 格子の各三角形との接触を outContacts に入れ、件数を返す。呼ぶたびに配列を空にする。
        /// 地表の下は固体とし、法線は地形から形へ向く上向きの単位ベクトル。球とカプセルは辺・頂点でも最近点の法線を使う。
        /// 球の中心やカプセルの軸上の最近点に開いた地表の穴が接し、常駐する地面が残っていない場合は、
        /// 三角形との距離が 0 でなければ、横や下を向く最近点の法線もそのまま返す。
        /// 箱の深さは各三角形の下の鉛直の柱と箱の共通部分の最深点から、面法線に沿って測る。
        /// 接触点は最深点の面への射影。最深点の XZ が三角形の辺・頂点なら滑らかな地形法線を使い、取得できなければ面法線を使う。
        /// 滑らかな法線の計算では、開いた地表の穴にしか使われていない格子の辺を除く。
        /// 手続きの作り方では 0。形の値は有限、半径・半長は非負、箱の軸は正規直交であること
        uint32_t OverlapSphere(const Math::Sphere& sphere, Container::VariableArray<Math::GeometryContact>& outContacts) const;
        uint32_t OverlapCapsule(const Math::Capsule& capsule, Container::VariableArray<Math::GeometryContact>& outContacts) const;
        uint32_t OverlapBox(const Math::OBB& box, Container::VariableArray<Math::GeometryContact>& outContacts) const;
        /// 非常駐タイルと開いた地表の穴の升目を除いて、最細段の三角形との接触を返す
        uint32_t OverlapSphere(const Math::Sphere& sphere, Container::VariableArray<Math::GeometryContact>& outContacts,
            const TerrainTileResidency* residency, const TerrainHoleStates* holes = nullptr) const;
        uint32_t OverlapCapsule(const Math::Capsule& capsule, Container::VariableArray<Math::GeometryContact>& outContacts,
            const TerrainTileResidency* residency, const TerrainHoleStates* holes = nullptr) const;
        uint32_t OverlapBox(const Math::OBB& box, Container::VariableArray<Math::GeometryContact>& outContacts,
            const TerrainTileResidency* residency, const TerrainHoleStates* holes = nullptr) const;

        /// 格子の地形に向けて形を並進掃引する。向きは正規化し、距離は m、法線の向きは接触時の位置で重なりと同じ規則で決める。
        /// 始点で接触・地中への侵入があれば最も深い接触を距離 0・bStartPenetrating で返す。
        /// 最小距離を確定できない IterationLimit は false を返し、outHit に未確定の安全側の位置を残す。
        /// 手続きの作り方・不正な入力・接触なしは false。距離 0 では零方向も許す
        bool SweepSphere(const Math::Sphere& sphere, const Math::Vector3& direction, float maxDistance,
            Math::GeometrySweepHit& outHit) const;
        bool SweepCapsule(const Math::Capsule& capsule, const Math::Vector3& direction, float maxDistance,
            Math::GeometrySweepHit& outHit) const;
        /// 非常駐タイルと開いた地表の穴の升目を除いて、最細段の三角形へ掃引する。
        /// 開いた地表の穴と非常駐タイルの境でも、常駐する地面が残っていなければ重なりと同じ規則で法線を返す。
        bool SweepSphere(const Math::Sphere& sphere, const Math::Vector3& direction, float maxDistance,
            Math::GeometrySweepHit& outHit, const TerrainTileResidency* residency,
            const TerrainHoleStates* holes = nullptr) const;
        bool SweepCapsule(const Math::Capsule& capsule, const Math::Vector3& direction, float maxDistance,
            Math::GeometrySweepHit& outHit, const TerrainTileResidency* residency,
            const TerrainHoleStates* holes = nullptr) const;

        /// 格子から作ったか
        bool IsGrid() const
        {
            return m_Grid != nullptr;
        }

        /// (x,z) が高さを引ける範囲か（手続きの作り方では常に true。格子では外周の頂点を含む内側）
        bool Contains(float x, float z) const;

        /// 格子の頂点の並び（手続きの作り方では Columns・Rows が 0）
        TerrainGridLayout GetGridLayout() const;

        /// 格子の頂点を囲む世界座標の軸並行境界を O(1) で返す。
        /// Y は造成後の最小・最大の高さ。X・Z は float で表せないときは外側へ丸める。
        /// 手続きの作り方・頂点のない格子では false を返し、outBounds は変えない
        bool GetBounds(Math::AABB& outBounds) const;

        /// 格子の頂点 (column, row) の高さ（ファイルの値、または NVTRN から復元した世界座標の高さ。造成の範囲は造成の後の値）。
        /// 格子の作り方で、番号が並びの内側のときだけ呼ぶ
        float GetGridVertexHeight(uint32_t column, uint32_t row) const;

        /// 格子の中身（float32 の little-endian、行優先）。LoadGrid では元のファイルの中身、
        /// CreateFromCookedTerrain では OriginY を加えて組み立てた高さ。手続きの作り方では空
        Container::Span<const uint8_t> GetGridBytes() const;

        /// 手続きの作り方の値（格子の作り方では既定の値のままで、意味を持たない）
        const TerrainHeightFieldParams &GetParams() const
        {
            return m_Params;
        }

    private:
        /// メサ（大きな台地）と、その脇に立つビュート（小さな孤立丘）。どちらも同じ形の式で、値の幅だけが違う
        struct Mesa
        {
            float CenterX = 0.0f;
            float CenterZ = 0.0f;
            /// 頂の半径[m]と、楕円の縦横比・向き[rad]
            float Radius = 0.0f;
            float Aspect = 1.0f;
            float Angle = 0.0f;
            /// 頂の高さ[m]（周りの地面からの高さ）
            float Height = 0.0f;
            /// 輪郭に足す 2 つの副の楕円（中心の長軸・短軸の向きの位置[m]、主の半径に対する大きさ（0 なら無い）、縦横比）。
            /// 主の楕円との和を取り、輪郭に大きな張り出しと入り込みを作る
            float LobeAlong[2] = {0.0f, 0.0f};
            float LobeAcross[2] = {0.0f, 0.0f};
            float LobeScale[2] = {0.0f, 0.0f};
            float LobeAspect[2] = {1.0f, 1.0f};
            /// 崖の幅[m]（頂の縁から足元まで。狭いほど切り立つ）
            float CliffWidth = 7.0f;
            /// 輪郭の崩れの大きさ（半径に対する割合）
            float EdgeRoughness = 0.28f;
            /// 頂の傾き（頂の中心から Angle と直交する向きへ 1 m 進むごとの高さの変化[m]）
            float TopTilt = 0.0f;
            /// 崖の途中の 2 つの段（高さの割合・崖から張り出す幅[m]）。段は縁の一部（ノイズが正の所）にだけ付く
            float BenchFraction[2] = {0.0f, 0.0f};
            float BenchWidth[2] = {0.0f, 0.0f};
            /// 崖錐（崖の下のなだらかな裾）の高さの割合と、崖から裾の端までの幅[m]
            float TalusFraction = 0.32f;
            float TalusWidth = 70.0f;
        };

        /// 造成の後の頂点の高さを grid に書く（LoadGrid だけが呼ぶ）。値が不正なら false
        static bool ApplyGrading(const TerrainGrading &grading, GridData &grid);
        /// 最細段の三角形と頂点の法線を求める。開閉を渡すのは地表の穴が開いているときだけ。
        TerrainNormal SampleTriangleNormal(float x, float z, TerrainNormalKind kind, const TerrainHoleStates* holes) const;
        float SampleMesas(float x, float z) const;
        float SampleGridHeight(float x, float z) const;
        TerrainNormal SampleGridNormal(float x, float z, float sampleSpacing) const;

        /// 格子の作り方のときだけ持つ（手続きの作り方では空）
        Container::TSharedPtr<const GridData> m_Grid;
        TerrainHeightFieldParams m_Params;
        Mesa m_Mesas[kMaxMesas];
        uint32_t m_MesaCount = 0;
        /// 砂丘の進む向き（単位ベクトル）
        float m_DuneDirX = 1.0f;
        float m_DuneDirZ = 0.0f;
    };

    /// 遠景の地形の記述（Scripts/Terrain/HorizonDem.py が書く horizon.json）の 1 つのメッシュ。
    /// メッシュのファイルは頂点ごとに float32 × 8（位置・法線・UV）、続けて三角形ごとに uint32 × 3（little-endian、見出しなし）。
    /// 法線が NaN の頂点は近景の格子の外周の頂点で、焼くときに近景の格子の SampleNormal で埋める
    struct TerrainHorizonMesh
    {
        /// メッシュの名前（英数字と _ だけ。クック済みメッシュの論理パスに使う）
        Container::AnsiString Name;
        /// メッシュのファイルのアセットの根からの道
        Container::AnsiString FilePath;
        /// ファイルの SHA-256（16 進の小文字）
        Container::AnsiString Sha256;
        uint32_t VertexCount = 0;
        uint32_t TriangleCount = 0;
    };

    /// 遠景の地形の記述を読み、メッシュの並びを outMeshes に入れる。descriptorPath はアセットの根からの道。
    /// 読めない・形式が約束と違うときは false を返し、outError に理由を書く
    bool LoadTerrainHorizonMeshes(Container::AnsiStringView descriptorPath,
                                  Container::VariableArray<TerrainHorizonMesh> &outMeshes, Container::AnsiString &outError);

    /// 遠景の地形の記述の形式の名前（記述の format）
    inline constexpr const char *kTerrainHorizonFormat = "norveslib.terrain-horizon.v1";

    /// 地表の分類の地図（Scripts/Terrain/TerrainMasks.py が書く surface.png）の、ワールドでの置き場と大きさ。
    /// 地図の u は X の最小から最大へ、v は Z の最小から最大へ（画像の 1 行目が Z の最小 = 北）
    struct TerrainSurfaceMaskLayout
    {
        float MinX = 0.0f;
        float MaxX = 0.0f;
        float MinZ = 0.0f;
        float MaxZ = 0.0f;
        uint32_t Width = 0;  // 画像の列の数
        uint32_t Height = 0; // 画像の行の数
    };

    /// 地表の分類の地図の記述（surface.json）を読み、地図の外縁を outLayout に入れる。descriptorPath はアセットの根からの道。
    /// 読めない・形式や大きさが約束と違う（外縁の幅が列の数 × 画素の広さと合わない）ときは false を返し、outError に理由を書く
    bool LoadTerrainSurfaceMaskLayout(Container::AnsiStringView descriptorPath, TerrainSurfaceMaskLayout &outLayout,
                                      Container::AnsiString &outError);

    /// 地表の分類の地図のある点の 5 つの分類の重み（0〜1。和は 1）
    struct TerrainSurfaceWeights
    {
        /// 露岩
        float Rock = 0.0f;
        /// 崖錐
        float Talus = 0.0f;
        /// 地表（細粒）
        float Fine = 0.0f;
        /// 地表（礫）
        float Gravel = 0.0f;
        /// 砂（沢底と吹きだまり。4 つの和の残り）
        float Sand = 0.0f;
    };

    /// 地表の分類の地図の中身を CPU で引く（草・低木を撒く所を決めるのに使う）。作った後は読み取りだけで、
    /// 複数のスレッドから同時に引いてよい
    class TerrainSurfaceMask
    {
    public:
        /// 地図の記述（surface.json）と、その file が指す PNG を読む。descriptorPath はアセットの根からの道。
        /// 読めない・中身が約束と違う（PNG の大きさが記述と違う）ときは空を返し、outError に理由を書く
        static Container::TSharedPtr<const TerrainSurfaceMask> Load(Container::AnsiStringView descriptorPath,
                                                                    Container::AnsiString &outError);

        /// (x,z) の重みを、画素の中心の間で線形に補間して outWeights に入れる。地図の外なら false（outWeights は変えない）
        bool Sample(float x, float z, TerrainSurfaceWeights &outWeights) const;

        const TerrainSurfaceMaskLayout &GetLayout() const
        {
            return m_Layout;
        }

        /// Load だけが使う
        TerrainSurfaceMask(const TerrainSurfaceMaskLayout &layout, Container::VariableArray<uint8_t> &&pixels);

    private:
        TerrainSurfaceMaskLayout m_Layout;
        /// RGBA8、1 行目が Z の最小（北）
        Container::VariableArray<uint8_t> m_Pixels;
    };

    /// 遠景の地図（Scripts/Terrain/FarMacro.py が書く far.png。R・G = 法線の X・Z、B = 岩肌・A = 土の重み）の記述（far.json）を読み、
    /// 地図の外縁を outLayout に入れる。並びと検査は LoadTerrainSurfaceMaskLayout と同じで、チャンネルの名前だけが違う
    bool LoadTerrainFarMapLayout(Container::AnsiStringView descriptorPath, TerrainSurfaceMaskLayout &outLayout,
                                 Container::AnsiString &outError);

    /// 荒野のシーン（wasteland）の地形の値。クッカーと Game が同じ値を使う
    namespace WastelandTerrain
    {
        /// 地形の一辺の半分[m]（原点が中心の 2 km 四方）
        inline constexpr float kHalfExtent = 1000.0f;
        /// メッシュの格子の間隔[m]
        inline constexpr float kGridSpacing = 1.0f;
        /// 区画の一辺の格子の数（区画ごとに 1 つのメッシュに焼く）
        inline constexpr uint32_t kTileCells = 500u;
        /// 区画の並び（一辺あたり）。kTileCells × kTilesPerSide × kGridSpacing = 2 × kHalfExtent
        inline constexpr uint32_t kTilesPerSide = 4u;
        /// テクスチャの 1 枚が覆う広さ[m]（UV はワールドの XZ をこの値で割る）
        inline constexpr float kTextureTileMeters = 4.0f;
        /// 乱数の種
        inline constexpr uint32_t kSeed = 20261014u;

        /// 区画 (tileX, tileZ) のクック済みメッシュの論理パスの接頭辞。後ろに "<tileX>_<tileZ>.generated" を付ける
        inline constexpr const char *kCookedMeshLogicalPathPrefix = "Assets/Models/WastelandTerrain/WastelandTerrain_";

        /// Valley of the Gods の DEM を切り出した格子の記述（TerrainHeightField::LoadGrid に渡す。アセットの根からの道）。
        /// クッカーと Game が同じファイルを読む
        inline constexpr const char *kDemGridDescriptorPath = "Terrain/ValleyOfTheGods/height.json";

        /// 前哨地の中心（Docs/RenderingValidation/WastelandReference.md の候補 A。高さ 0 の基準の点）。道はここを通って
        /// +Z（南。Rooster Butte と Setting Hen Butte の方）へ延び、建物は道の両側に並ぶ
        inline constexpr float kOutpostX = 1199.5f;
        inline constexpr float kOutpostZ = 150.5f;

        /// 前哨地の造成の範囲。0 番が道（幅 6 m、Z −62〜+46）、1 番以降が建物の足元（建物のメッシュの範囲 + 1.5 m の正方形。
        /// Game/GameModes/Wasteland/WastelandLayout.cpp の建物が番号で中心を引く）。範囲を変えたら kOutpostGrade* の平面も当て直す
        inline constexpr uint32_t kOutpostRoadPad = 0u;
        inline constexpr TerrainGradePad kOutpostPads[] = {
            {kOutpostX + 0.0f, kOutpostZ - 8.0f, 3.0f, 54.0f, 6.0f},   // 道
            {kOutpostX + 9.0f, kOutpostZ - 30.0f, 3.3f, 3.3f, 5.0f},   // 見張り塔（北の入り口）
            {kOutpostX - 9.5f, kOutpostZ - 14.0f, 4.2f, 4.2f, 5.0f},   // 日干し煉瓦の廃屋
            {kOutpostX + 8.5f, kOutpostZ - 11.0f, 3.3f, 3.3f, 5.0f},   // 石積みの物置
            {kOutpostX + 10.0f, kOutpostZ + 3.0f, 4.2f, 4.2f, 5.0f},   // 日干し煉瓦の廃屋
            {kOutpostX - 8.5f, kOutpostZ + 6.0f, 3.3f, 3.3f, 5.0f},    // 石積みの物置
            {kOutpostX - 14.0f, kOutpostZ + 17.0f, 3.7f, 3.7f, 5.0f},  // 給水塔
            {kOutpostX + 16.0f, kOutpostZ + 24.0f, 3.7f, 3.7f, 5.0f},  // 風車
            {kOutpostX + 0.0f, kOutpostZ + 34.0f, 4.0f, 2.5f, 5.0f},   // 南の端の門（石のアーチが道をまたぐ）
        };
        inline constexpr uint32_t kOutpostPadCount = sizeof(kOutpostPads) / sizeof(kOutpostPads[0]);

        /// 造成の平面（前哨地の中心での高さ[m]と、X・Z へ 1 m あたりの傾き）。造成の範囲の内側の DEM の頂点に最小二乗で
        /// 当てた値（傾き 1.44°。内側の頂点の平面からのずれは RMS 0.17 m・最大 0.57 m）
        inline constexpr float kOutpostGradeHeight = 0.0422f;
        inline constexpr float kOutpostGradeSlopeX = 0.020678f;
        inline constexpr float kOutpostGradeSlopeZ = -0.014282f;

        /// 前哨地の造成（クッカーが区画を焼くときと Game が高さを引くときが同じ値を使う）
        TerrainGrading MakeOutpostGrading();

        /// 荒野の DEM の格子（kDemGridDescriptorPath）を、前哨地の造成を掛けて読む。クッカーと Game はこれを通す
        Container::TSharedPtr<const TerrainHeightField> LoadDemGrid(Container::AnsiString &outError);

        /// DEM の格子から焼く区画の一辺の升目の数（区画ごとに 1 つのメッシュに焼く）。区画は格子の最初の頂点から並べ、
        /// 東端・南端の区画は残りの升目だけを持つ。Scripts/Terrain/WriteTerrainAssetSet.py もこの値を読む
        inline constexpr uint32_t kDemTileCells = 500u;

        /// DEM の区画 (tileX, tileZ) のクック済みメッシュの論理パスの接頭辞。後ろに "<tileX>_<tileZ>.generated" を付ける
        inline constexpr const char *kDemCookedMeshLogicalPathPrefix = "Assets/Models/WastelandTerrain/WastelandDem_";

        /// 格子の一辺の頂点の数から、その向きの DEM の区画の数を求める（升目の数を kDemTileCells で割って切り上げる）
        inline constexpr uint32_t DemTileCount(uint32_t vertexCount)
        {
            return vertexCount < 2u ? 0u : (vertexCount - 2u) / kDemTileCells + 1u;
        }

        /// DEM の区画 tile の、その向きの最初の升目の番号と升目の数。区画が範囲の外なら升目の数が 0
        inline constexpr void DemTileCellRange(uint32_t tile, uint32_t vertexCount, uint32_t &outFirstCell,
                                               uint32_t &outCellCount)
        {
            outFirstCell = tile * kDemTileCells;
            const uint32_t totalCells = vertexCount < 2u ? 0u : vertexCount - 1u;
            outCellCount = tile < DemTileCount(vertexCount)
                               ? (totalCells - outFirstCell < kDemTileCells ? totalCells - outFirstCell : kDemTileCells)
                               : 0u;
        }

        /// DEM の格子の外側を覆う遠景の地形の記述（LoadTerrainHorizonMeshes に渡す。アセットの根からの道）。
        /// 一覧（Assets/AssetSets/WastelandTerrain.json）では source_path をこの記述にした terrain-tile:dem:<n>,0 が
        /// 記述の n 番目のメッシュを表す（Scripts/Terrain/WriteTerrainAssetSet.py が書く）
        inline constexpr const char *kHorizonDescriptorPath = "Terrain/ValleyOfTheGods/horizon.json";

        /// 遠景のメッシュのクック済みメッシュの論理パスの接頭辞。後ろに "<名前>.generated" を付ける
        inline constexpr const char *kHorizonCookedMeshLogicalPathPrefix = "Assets/Models/WastelandTerrain/WastelandHorizon_";

        /// DEM の格子から焼いた地表の分類の地図の記述（LoadTerrainSurfaceMaskLayout に渡す。アセットの根からの道）
        inline constexpr const char *kSurfaceMaskDescriptorPath = "Terrain/ValleyOfTheGods/surface.json";
        /// 地表の分類の地図のテクスチャの論理パス（一覧 Assets/AssetSets/WastelandTerrain.json が線形の BC7 で焼く）
        inline constexpr const char *kSurfaceMaskTexturePath = "Assets/Terrain/ValleyOfTheGods/surface.png";

        /// 遠景の地図の記述（LoadTerrainFarMapLayout に渡す。アセットの根からの道）
        inline constexpr const char *kFarMapDescriptorPath = "Terrain/ValleyOfTheGods/far.json";
        /// 遠景の地図のテクスチャの論理パス（一覧 Assets/AssetSets/WastelandTerrain.json が線形の BC7 で焼く）
        inline constexpr const char *kFarMapTexturePath = "Assets/Terrain/ValleyOfTheGods/far.png";

        /// 荒野の地形の高さ場の値
        TerrainHeightFieldParams MakeParams();
    } // namespace WastelandTerrain

} // namespace NorvesLib::Core::Rendering::Terrain
