#pragma once

#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Rendering/GasSimulationTypes.h"
#include "Rendering/GridSimulation.h"
#include "Rendering/IViewPass.h"
#include "Rendering/QualitySettings.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
    struct GasDomainState
    {
        GridSimulationGridState Velocity;
        GridSimulationGridState DensityTemperature;
    };

    /**
     * @brief 主カメラからの距離、品質、画像の容量に応じて、GridSimulationPass が更新する 2 次元と 3 次元の気体の領域を選ぶ。
     * 格子の画像を公開するだけで描画は行わない。影（CSM・VSM）、RT の影と反射、RTGI、
     * ビジビリティバッファ、MegaGeometry の描画は変えず、速度と反応のマスクにも書き込まない。
     * パストレーサーの構成には含めない。
     */
    class GasSimulationPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        explicit GasSimulationPass(const Container::TWeakPtr<GridSimulation>& simulation) : m_Simulation(simulation) {}
        ~GasSimulationPass() override = default;
        const char* GetName() const override { return "GasSimulationPass"; }
        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(ViewRenderContext&) override {}
        void Execute(RenderGraphResources&, ViewRenderContext&) override {}

        void SetQuality(const QualityGasSettings& quality) { m_Quality = quality; }
        /**
         * @brief パスが有効で、格子に領域が残っていれば停止中も true。格子の破棄後は false。
         * 最後の刻みの結果と開始時の画像を返す。読めるかどうかは bValid と bPreviousValid で調べる。
         */
        bool GetDomainState(Identity name, GasDomainState& outState) const;
        /** @brief 同名の 2 次元の領域とは別に、3 次元の領域の状態を GetDomainState と同じ条件で返す。 */
        bool GetVolumeState(Identity name, GasDomainState& outState) const;

    private:
        struct DomainKey
        {
            Identity Name;
            bool bVolume;

            bool operator==(const DomainKey&) const = default;

            struct Hasher
            {
                size_t operator()(const DomainKey& key) const
                {
                    return Identity::Hasher{}(key.Name) ^ static_cast<size_t>(key.bVolume);
                }
            };
        };

        struct Registration
        {
            Identity GridName;
            uint64_t RegistrationId;
            uint32_t Width;
            uint32_t Height;
            float CellSizeMeters;
            uint32_t PressureIterations;
            uint32_t ResetSerial;
            uint32_t Depth;

            bool IsRegistered(const GridSimulation& simulation) const
            {
                return simulation.GetDomainRegistrationId(GridName) == RegistrationId;
            }
        };

        void Update(const ViewRenderContext& context);
        bool GetState(DomainKey key, GasDomainState& outState) const;
        template<typename TDomain>
        uint64_t GetMemoryBytes(const TDomain& desc);
        // 新しく登録したときだけ true を返す。大きさを変えて登録し直した場合も含む。
        template<typename TDomain>
        bool UpdateDomain(GridSimulation& simulation, const ViewRenderContext& context, const TDomain& desc);

        Container::TWeakPtr<GridSimulation> m_Simulation;
        QualityGasSettings m_Quality;
        Container::UnorderedMap<DomainKey, Registration, DomainKey::Hasher> m_Active;
        // 画像の容量が足りずに登録を外した領域。登録できるか、場面から消えるか、距離の上限を超えるまで覚える。
        Container::VariableArray<DomainKey> m_StoppedByMemory;
        Container::UnorderedMap<uint64_t, uint64_t> m_MemoryBytesByResolution;
        Container::VariableArray<GasDomainCandidate> m_Candidates;
        Container::VariableArray<uint32_t> m_Selected;
        Container::VariableArray<uint32_t> m_Retained;
        Container::VariableArray<uint32_t> m_NewlyStoppedByMemory;
#if NORVES_ENABLE_LOGGING
        bool m_bLimitWarned = false;
#endif
    };
} // 名前空間 NorvesLib::Core::Rendering
