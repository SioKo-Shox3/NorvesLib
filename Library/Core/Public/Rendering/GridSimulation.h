#pragma once

#include "Rendering/GridSimulationTypes.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    class RenderGraphBuilder;
    struct ViewRenderContext;

    // 1 領域が 1 フレームに記録できる dispatch の仮の上限。窓の処理も含む。
    inline constexpr uint32_t GridSimulationMaxDispatchesPerFrame = 1024u;

    struct GridSimulationGridState
    {
        RHI::TexturePtr Current;  // 最後に書いた画像
        RHI::TexturePtr Previous; // 直前に書いた画像。1 枚の格子では Current と同じ。
        Identity CurrentName;  // GridSimulation.<領域>.<格子>
        Identity PreviousName; // GridSimulation.<領域>.<格子>.Previous
        // 画像ごとの窓の最小の角（m）。窓を移した後は、2 枚の原点が異なることがある。
        double CurrentOriginXZ[2] = {};
        double PreviousOriginXZ[2] = {};
        float CellSizeMeters = 0.0f;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        float Alpha = 0.0f; // 描画の補間に使う、固定刻みに対する余りの割合
        float StepSeconds = 0.0f;
        bool bValid = false; // Current が初期化されて読める。
        bool bPreviousValid = false;
    };

    /**
     * @brief 描画側で領域を登録し、2 次元の格子を固定刻みで更新する。
     * 自身は描画せず、影、RT、ビジビリティバッファ、MegaGeometry、パストレーサーの経路を変えない。
     * 品質ごとの負荷は利用側が GridSimulationFrameInput の設定の bEnabled と MaxStepsPerFrame で調整する。
     */
    class GridSimulation
    {
    public:
        GridSimulation();
        ~GridSimulation();
        GridSimulation(const GridSimulation&) = delete;
        GridSimulation& operator=(const GridSimulation&) = delete;

        /** 描画側で登録する。同名の領域は置き換え、最初の更新時に画像を初期化する。 */
        bool RegisterDomain(const GridSimulationDomainDesc& desc);
        bool UnregisterDomain(Identity domain);
        /** 登録した定数と同じバイト数で差し替える。次に準備するフレームから使う。 */
        bool SetStageConstants(Identity domain, Identity stage, Container::Span<const uint8_t> bytes);
        bool HasDomains() const;
        /** 格子が登録されていれば true。Declare 後はそのフレームの公開内容を返す。画像の有効性は bValid で調べる。 */
        bool GetGridState(Identity domain, Identity grid, GridSimulationGridState& outState) const;

    private:
        friend class GridSimulationPass;
        struct Domain;

        size_t FindDomain(Identity name) const;
        void Initialize(const ViewRenderContext& context);
        void Shutdown();
        void Prepare(const ViewRenderContext* context, RenderGraphBuilder* builder);
        void Execute(ViewRenderContext& context);

        RHI::IDevice* m_Device = nullptr;
        RHI::SamplerPtr m_Sampler;
        Container::VariableArray<Container::TUniquePtr<Domain>> m_Domains;
    };
} // 名前空間 NorvesLib::Core::Rendering
