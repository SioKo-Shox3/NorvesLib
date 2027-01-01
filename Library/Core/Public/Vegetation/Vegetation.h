#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/SkyOcclusion.h"
#include "Vegetation/DrynessMap.h"
#include "Vegetation/ProtectionMap.h"
#include "Vegetation/TrailDepositQueue.h"
#include "Vegetation/VegetationState.h"

#include <cstdint>

namespace NorvesLib::Core::Component
{
    class TrailDepositComponent;
    class TrailDepositGatherer;
}

namespace NorvesLib::Core::Rendering
{
    struct GrassFieldRenderData;
    class RenderWorld;
    namespace Terrain
    {
        class TerrainHeightField;
    }
}

namespace NorvesLib::Core::Vegetation
{
    class GrassField;

    /**
     * @brief GameThread 専用。草の場を借用し、枯れ度マップ、保護地図、世界の時計、植生と踏み跡の状態を持つ。
     * 踏み跡にまだ足していない移動も保存し、踏み跡の差を捨てるときに一緒に捨てる。
     * 日数は呼び手が時計の Advance で進める。EnvironmentSystem の時刻とは連動しない。
     */
    class Vegetation
    {
    public:
        Vegetation() noexcept;
        ~Vegetation();
        Vegetation(const Vegetation&) = delete;
        Vegetation& operator=(const Vegetation&) = delete;
        Vegetation(Vegetation&&) = delete;
        Vegetation& operator=(Vegetation&&) = delete;

        WorldSimulationClock& GetWorldSimulationClock() noexcept;
        const WorldSimulationClock& GetWorldSimulationClock() const noexcept;
        VegetationState& GetVegetationState() noexcept;
        const VegetationState& GetVegetationState() const noexcept;
        TrailField& GetTrailField() noexcept;
        const TrailField& GetTrailField() const noexcept;
        TrailDepositQueue& GetTrailDepositQueue() noexcept;
        const TrailDepositQueue& GetTrailDepositQueue() const noexcept;

        /** @brief 新しいゲームの開始時や場面を替えるときに呼び手が時計、植生、踏み跡を初期化し、未反映の移動も消す。 */
        bool ResetSimulation() noexcept;
        /**
         * @brief 時計、植生、踏み跡を進めずに保存する。未反映の線分と升目ごとの量も含める。
         * 寸法の変更で線分が世界の外に出ていたら保存できない。失敗時は出力を変えない。
         */
        bool SerializeSimulation(Container::VariableArray<uint8_t>& outBytes) const noexcept;
        /**
         * @brief 時計、植生、踏み跡、未反映の移動を復元し、外れたチャンクも含めて復元後の時計に追いつかせる。
         * 入力の持ち主を先に復元し、焼いた踏み跡の格子を AttachBase で付けておくこと。
         * 焼いた踏み跡のハッシュ、刻み、チャンクや升目の寸法が違えば、踏み跡の差と今日の量、未反映の移動を捨てる。
         * 植生の差だけを捨てるときは移動を残す。版 1 の保存には未反映の移動がないため空にする。
         * 遅れた分には保存した保護を使い、続きは次の刻みか AddSegment の始めにある地図に従う。
         * 保護領域は復元の前でも後でも、次の刻みが始まるまでに登録すればよい。
         * 両方の差を戻せたら Restored、差を捨てたらその理由を返す。両方なら植生の理由を優先する。
         * どちらの差を捨てたかはログに残す。データが不正なときや時計の進行中、入力の問い合わせ中は何も変えない。
         */
        VegetationRestoreResult RestoreSimulation(Container::Span<const uint8_t> bytes) noexcept;

        /** @brief 場を借用して登録する。null または別の場が登録済みなら false。同じ場の再登録は成功する。 */
        bool RegisterGrassField(GrassField* pField);
        /** @brief 登録中の場と一致するときだけ解除する。場を破棄する前に呼ぶこと。 */
        bool UnregisterGrassField(GrassField* pField);
        GrassField* GetGrassField();
        const GrassField* GetGrassField() const;
        /** @brief GameThread 専用。次の PublishRenderData で描画データに載せる高さ場を設定する。 */
        void SetGroundHeightField(Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> heightField);
        /** @brief GameThread 専用。次の PublishRenderData で描画データに載せる高さ場を取得する。 */
        const Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField>& GetGroundHeightField() const;
        /** @brief 枯れ度マップを取得する。 */
        DrynessMap& GetDrynessMap();
        /** @brief 読み取り専用の枯れ度マップを取得する。 */
        const DrynessMap& GetDrynessMap() const;
        /**
         * @brief 植生と踏み跡が使う唯一の保護の地図を返す。
         * 保護を変えるには、地図の領域を追加・変更・削除する。
         * 刻みの途中で変えた分は、植生にも踏み跡にも次の刻みから効く。
         * 時計が止まっている間に踏み跡を足すときは、その時点の地図を使う。
         */
        ProtectionMap& GetProtectionMap();
        const ProtectionMap& GetProtectionMap() const;
        /** @brief World のチャンネルの dt（ポーズとヒットストップに従う）で進める。 */
        void Tick(float worldDeltaSeconds);
        /** @brief GameThread で変更時だけ草と下草の描画データを公開する。未登録なら草は null、下草は削除する。 */
        void PublishRenderData(Rendering::RenderWorld& renderWorld);
        /** @brief 毎フレーム GameThread で呼ぶ。焦点の XZ に近い順に GPU の上限まで源を選び、描画へ渡す（0 件でも渡す）。 */
        void PublishDrynessSources(Rendering::RenderWorld& renderWorld, float focusX, float focusZ);

    private:
        friend class Component::TrailDepositComponent;
        friend class Component::TrailDepositGatherer;

        struct Undergrowth
        {
            Rendering::SkyOcclusionFieldLayout Layout;
            Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel> Texels;
            bool bValid = false;
        };

        // 植生と踏み跡が借りる地図は、両方の破棄が終わるまで保持する。
        ProtectionMap m_ProtectionMap;
        VegetationState m_State;
        TrailField m_TrailField;
        WorldSimulationClock m_Clock;
        TrailDepositQueue m_TrailDepositQueue{m_Clock, m_TrailField};
        Container::TUniquePtr<Component::TrailDepositGatherer> m_TrailDepositGatherer;
        DrynessMap m_DrynessMap;
        Container::VariableArray<DrynessSource> m_GpuDrynessSources;
        Container::VariableArray<Rendering::WorldFieldDrynessSource> m_RenderDrynessSources;
        GrassField* m_pGrassField = nullptr;
        Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> m_GroundHeightField;
        Container::TSharedPtr<const Rendering::GrassFieldRenderData> m_PublishedData;
        Undergrowth m_Undergrowth;
        bool m_bPublishedOnce = false;
    };
} // namespace NorvesLib::Core::Vegetation
