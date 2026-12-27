#pragma once

#include "Rendering/MaterialTypes.h"
#include "Rendering/TemporalAA.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "RHI/RHITypes.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /**
     * @brief GBuffer に使うシェーダーの組。
     *
     * 各シェーダーには ShaderManager に渡すファイル名を指定する。エンジンの
     * シェーダー置き場からの相対パスまたは絶対パスを使う。VertexShader と
     * SkinnedVertexShader が空なら、それぞれ gbuffer.vert と skinned_gbuffer.vert を使う。
     * VertexShader と SkinnedVertexShader には binding 1 を読まない頂点シェーダーを指定する。
     * 第 2 頂点ストリームがない描画には拡張用の頂点シェーダーを使わない。
     * FragmentShader は必須。
     * MegaGeometry の GBuffer 描画には MegaFragmentShader と MegaExtraFragmentShader を使う。
     *
     * フラグメントシェーダーは Assets/Shaders/Common/GBufferEncoding.glsl の
     * GBufferEncodeNormal などの書き込み関数に従い、Albedo・Normal・Material・
     * Emissive・Velocity の 5 枚へ書き込む。set 0 の UBO、PBR テクスチャ 6 枚、
     * インスタンス、スキン用 binding 8〜10、VT フィードバックと頂点入力の配置は
     * 標準の GBuffer シェーダーと同じものを受ける。
     * FS は環境の UBO（set 0 / binding 13）を読み、GBuffer へ書く前に
     * ApplyWetSurfaceFromEnvironment を呼ぶ。濡れの感度は DefaultLit の P0、未指定は 1。
     */
    struct GBufferProgramDesc
    {
        Container::String Name;
        Container::String VertexShader;
        Container::String FragmentShader;
        Container::String SkinnedVertexShader;

        /**
         * @brief 頂点シェーダーが頂点を動かす場合に真にする。
         * 方向光の影では、拡張頂点を持つ不透明なメッシュに拡張入力付きの頂点シェーダーを使う。
         * 切り抜き描画、点光源の影、拡張の影の描き手、MegaGeometry、インポスターは対象外。
         */
        bool bDisplacesVertices = false;

        /**
         * @brief 第 2 頂点ストリームを持つ通常の描画に使う頂点シェーダー。
         * Common/VertexExtra.glsl に従い、binding 1 の MeshVertexExtra を location 3〜5 で読む。
         * 標準の拡張用シェーダーを使う場合は gbuffer_ext.vert を指定する。
         * 空なら拡張を読まず、拡張がない描画と同じく VertexShader を使う。
         */
        Container::String ExtraVertexShader;

        /**
         * @brief 第 2 頂点ストリームを持つスキン描画に使う頂点シェーダー。
         * ExtraVertexShader と同じ配置で拡張を読む。標準の拡張用シェーダーは skinned_gbuffer_ext.vert。
         * 空なら拡張を読まず、拡張がない描画と同じく SkinnedVertexShader を使う。
         */
        Container::String SkinnedExtraVertexShader;

        /**
         * @brief MegaGeometry の GBuffer 描画で megageometry.vert と組み合わせる断片シェーダー。
         * MEGAGEOMETRY_FRAGMENT_NO_MAIN を定義して Common/MegaGeometryFragment.glsl を取り込み、
         * 標準と同じ記述子の配置と location 0〜9 の入力を使って GBuffer の 5 枚に書く。
         * こちらと MegaExtraFragmentShader が両方とも空なら標準で描く。
         * 独自プログラムでは LOD 遷移と視界確保のディザを断片シェーダーに任せる。デバッグ表示には標準を使う。
         */
        Container::String MegaFragmentShader;

        /**
         * @brief 拡張の頂点を持つメッシュを含む区間で megageometry_ext.vert と組み合わせる断片シェーダー。
         * 上記に加えて MEGAGEOMETRY_VERTEX_EXTRA を定義し、location 13〜15 から
         * ワールド空間の接線と符号、頂点色、UV1 を読む。
         * MegaFragmentShader が空なら拡張のない区間でも使う。ExtraParams のアドレスが 0 か
         * drawExtras が拡張なしを示すとき、頂点シェーダーは接線に 0、頂点色に白、UV1 に 0 を渡す。
         */
        Container::String MegaExtraFragmentShader;
    };

    struct GBufferPipelineKey
    {
        GBufferProgramId Program = kStandardGBufferProgramId;
        RHI::CullMode Cull = RHI::CullMode::Back;
        bool bAlphaClip = false; ///< Masked または視界確保の遮蔽物用の切り抜きの変種。
        RHI::PolygonMode Polygon = RHI::PolygonMode::Fill;
        bool bSkinned = false;
        bool bLodCrossfade = false; ///< 段の遷移のディザの変種（gbuffer_crossfade.frag）。
        /**
         * @brief 描画が第 2 頂点ストリームを持つ。
         * 標準は拡張用の VS・FS を使い、独自プログラムは拡張用の VS を宣言したときだけ binding 1 を読む。
         */
        bool bVertexExtra = false;

        bool operator==(const GBufferPipelineKey& other) const = default;

        struct Hasher
        {
            size_t operator()(const GBufferPipelineKey& key) const noexcept
            {
                uint64_t hash = 14695981039346656037ull;
                constexpr uint64_t prime = 1099511628211ull;
                hash = (hash ^ key.Program) * prime;
                hash = (hash ^ static_cast<uint32_t>(key.Cull)) * prime;
                hash = (hash ^ static_cast<uint32_t>(key.bAlphaClip)) * prime;
                hash = (hash ^ static_cast<uint32_t>(key.Polygon)) * prime;
                hash = (hash ^ static_cast<uint32_t>(key.bSkinned)) * prime;
                const uint32_t flags = static_cast<uint32_t>(key.bLodCrossfade) |
                                       (static_cast<uint32_t>(key.bVertexExtra) << 1);
                hash = (hash ^ flags) * prime;
                return static_cast<size_t>(hash);
            }
        };
    };

    /** @brief GBuffer の切り抜き方式。数値はシェーダーの UBO の方式の値と一致させる。 */
    enum class GBufferAlphaClip : uint8_t
    {
        None = 0,
        Test = 1,
        Hash = 2
    };

    /** @brief Hash の位相の周期。GLSL の ALPHA_CLIP_HASH_PHASE_COUNT と同じ値に保ち、TAA のジッタの周期と一致させる。 */
    inline constexpr uint32_t GBufferAlphaHashPhaseCount = 8u;
    static_assert(GBufferAlphaHashPhaseCount == TemporalAAJitterSampleCount,
                  "GBuffer alpha hash phase count must match the TAA jitter sample count");

    /**
     * @brief Masked の切り抜き方式を求める。不透明度が 1 未満なら残像として Hash で切り抜き、TAA が掛からないビューでは Test に落とす。
     * 視界確保の印だけが付いた不透明の材質は None のままにする。
     */
    GBufferAlphaClip ResolveGBufferAlphaClip(const MaterialResourceData* material, bool bTemporalAAApplied, float opacity = 1.0f);

    /**
     * @brief 標準の不透明の経路に載せず、別に描く材質かを求める。
     *
     * 独自プログラム・Masked・両面・視界確保の遮蔽物を対象とする。
     * 可視バッファが on のときは ID のラスタから外して解決の後に重ね、fallback では標準の後に分けて描く。
     * 不透明度が 1 未満なら残像として Hash で切り抜くため、重ねの経路へ送る。
     * 早期の深度の恩恵を標準の不透明の材質に残す。
     */
    bool RequiresGBufferOverlay(const MaterialResourceData* material, float opacity = 1.0f);

    /**
     * @brief 材質と描画の種類から鍵を作る。プログラムにかかわらず、第 2 頂点ストリームの有無を鍵に残す。
     * 不透明度が 1 未満なら残像として Hash で切り抜くパイプラインを選ぶ。
     */
    GBufferPipelineKey MakeGBufferPipelineKey(const MaterialResourceData* material, bool bSkinned, bool bWireframe,
                                             float opacity = 1.0f, bool bVertexExtra = false);

    /** @brief 描画スレッド専用のパイプライン表。失敗も Clear まで記憶し、ロックは行わない。 */
    template <typename Pipeline>
    class TGBufferPipelineTable
    {
    public:
        /** @brief creator は鍵を受け取り、成功した値または null を返す。 */
        template <typename Creator>
        Pipeline GetOrCreate(const GBufferPipelineKey& key, Creator&& creator)
        {
            const auto found = m_Pipelines.find(key);
            if (found != m_Pipelines.end())
            {
                return found->second;
            }

            Pipeline pipeline = creator(key);
            m_Pipelines.emplace(key, pipeline);
            if (pipeline)
            {
                ++m_CreatedCount;
            }
            return pipeline;
        }

        /** @brief 作成済みの値を取得する。存在しない鍵や作成に失敗した鍵は null を返す。 */
        Pipeline Find(const GBufferPipelineKey& key) const
        {
            const auto found = m_Pipelines.find(key);
            return found == m_Pipelines.end() ? Pipeline{} : found->second;
        }

        /** @brief Clear 以降に作成に成功した数。 */
        uint32_t GetCreatedCount() const { return m_CreatedCount; }

        /** @brief 描画先の render pass の変更時や停止時に、成功と失敗の記録を消す。 */
        void Clear()
        {
            m_Pipelines.clear();
            m_CreatedCount = 0;
        }

    private:
        Container::UnorderedMap<GBufferPipelineKey, Pipeline, GBufferPipelineKey::Hasher> m_Pipelines;
        uint32_t m_CreatedCount = 0;
    };

    using GBufferPipelineTable = TGBufferPipelineTable<RHI::PipelinePtr>;

    /** @brief ゲームスレッドの登録操作を描画スレッドへ反映する登録簿。 */
    class GBufferProgramRegistry
    {
    public:
        GBufferProgramRegistry();
        ~GBufferProgramRegistry();

        GBufferProgramRegistry(const GBufferProgramRegistry&) = delete;
        GBufferProgramRegistry& operator=(const GBufferProgramRegistry&) = delete;

        /** @brief ゲームスレッドで登録する。初期化の窓だけ即時反映する。別名との ID 衝突も拒否する。 */
        bool Register(const GBufferProgramDesc& desc);
        /** @brief ゲームスレッドで登録解除する。初期化の窓だけ即時反映する。 */
        bool Unregister(const char* name);

        /** @brief ゲームスレッドが走り出す前に初期化の窓を閉じる。 */
        void CloseInitializationWindow();
        /** @brief 描画スレッドで保留操作を反映し、初期化の窓を閉じる。 */
        void ApplyPending();

        /** @brief 描画スレッド専用。結果は次の反映または破棄まで有効。初期化中の即時反映も含む。 */
        const GBufferProgramDesc* Find(GBufferProgramId id) const;
        /** @brief 描画スレッド専用。反映済みの内容が変わるたび増える版。 */
        uint64_t GetRevision() const;

    private:
        struct State;
        Container::TUniquePtr<State> m_State;
    };
} // namespace NorvesLib::Core::Rendering
