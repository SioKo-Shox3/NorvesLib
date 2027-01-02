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
     * @brief 主カメラからの距離と品質に応じて、GridSimulationPass が更新する気体の領域を選ぶ。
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

    private:
        struct Registration
        {
            Identity GridName;
            uint64_t RegistrationId;
            uint32_t Width;
            uint32_t Height;
            float CellSizeMeters;
            uint32_t PressureIterations;
            uint32_t ResetSerial;

            bool IsRegistered(const GridSimulation& simulation) const
            {
                return simulation.GetDomainRegistrationId(GridName) == RegistrationId;
            }
        };

        void Update(const ViewRenderContext& context);
        uint64_t GetMemoryBytes(const GasDomainDesc& desc);
        void UpdateDomain(GridSimulation& simulation, const ViewRenderContext& context, const GasDomainDesc& desc);

        Container::TWeakPtr<GridSimulation> m_Simulation;
        QualityGasSettings m_Quality;
        Container::UnorderedMap<Identity, Registration, Identity::Hasher> m_Active;
        Container::UnorderedMap<uint64_t, uint64_t> m_MemoryBytesByResolution;
        Container::VariableArray<GasDomainCandidate> m_Candidates;
        Container::VariableArray<uint32_t> m_Selected;
        Container::VariableArray<uint32_t> m_Retained;
#if NORVES_ENABLE_LOGGING
        bool m_bLimitWarned = false;
#endif
    };
} // 名前空間 NorvesLib::Core::Rendering
