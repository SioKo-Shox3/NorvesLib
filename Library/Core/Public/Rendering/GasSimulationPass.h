#pragma once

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
     * @brief 主カメラからの距離と品質に応じて、GridSimulationPass が更新する気体の領域を選ぶ。
     * 格子の画像を公開するだけで描画は行わない。影（CSM・VSM）、RT の影と反射、RTGI、
     * ビジビリティバッファ、MegaGeometry の描画は変えず、速度と反応のマスクにも書き込まない。
     * パストレーサーの構成には含めない。
     */
    class GasSimulationPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        explicit GasSimulationPass(GridSimulation& simulation) : m_Simulation(simulation) {}
        ~GasSimulationPass() override = default;
        const char* GetName() const override { return "GasSimulationPass"; }
        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(ViewRenderContext&) override {}
        void Execute(RenderGraphResources&, ViewRenderContext&) override {}

        void SetQuality(const QualityGasSettings& quality) { m_Quality = quality; }
        /** @brief 選択され登録中の領域なら true。画像を読めるかは各格子の bValid で調べる。 */
        bool GetDomainState(Identity name, GasDomainState& outState) const;

    private:
        struct Registration
        {
            Identity GridName;
            uint32_t Width;
            uint32_t Height;
            float CellSizeMeters;
            uint32_t PressureIterations;
            uint32_t ResetSerial;
        };

        void Update(const ViewRenderContext& context);
        void UpdateDomain(const GasDomainDesc& desc);

        GridSimulation& m_Simulation;
        QualityGasSettings m_Quality;
        Container::UnorderedMap<Identity, Registration, Identity::Hasher> m_Active;
        Container::VariableArray<GasDomainCandidate> m_Candidates;
        Container::VariableArray<uint32_t> m_Selected;
#if NORVES_ENABLE_LOGGING
        bool m_bLimitWarned = false;
        bool m_bCapacityWarned = false;
#endif
    };
} // 名前空間 NorvesLib::Core::Rendering
