#pragma once

#include "Rendering/FrameResourceOwner.h"
#include "Rendering/GridSimulationMemory.h"
#include "RHI/RHITypes.h"

namespace NorvesLib::Core::Rendering
{
    class RenderGraphBuilder;
    struct ViewRenderContext;

    struct GridSimulationGridState
    {
        RHI::TexturePtr Current;  // 最後に書いた画像
        RHI::TexturePtr Previous; // 直前に書いた画像。1 枚の格子では Current と同じ。
        Identity CurrentName;  // GridSimulation.<領域>.<格子>
        Identity PreviousName; // GridSimulation.<領域>.<格子>.Previous
        // 窓の原点の X 座標と Z 座標（m）。窓を移した後も「今」と「前」の原点は同じ。
        double CurrentOriginXZ[2] = {};
        double PreviousOriginXZ[2] = {};
        float CellSizeMeters = 0.0f;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        float Alpha = 0.0f; // 描画の補間に使う、固定刻みに対する余りの割合
        float StepSeconds = 0.0f;
        bool bValid = false; // Current が初期化されて読める。
        bool bPreviousValid = false;
        double CurrentOriginY = 0.0; // 3 次元の格子がない領域では、どちらの Y 座標も 0。
        double PreviousOriginY = 0.0;
        GridSimulationDimension Dimension = GridSimulationDimension::Grid2D;
        uint32_t Depth = 1u; // 縮小後の Y 方向の升目数。2 次元なら 1。
    };

    /**
     * @brief 描画側で領域を登録し、2 次元と 3 次元の格子を固定刻みで更新する。
     * 作業画像を含む全領域の画像にメモリの上限を設け、更新中の領域を優先する。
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

        /** 画像の上限を次の更新から適用する。登録時は設定した上限をすぐに使う。 */
        void SetMemorySettings(const GridSimulationMemorySettings& settings);
        const GridSimulationMemorySettings& GetMemorySettings() const;
        /** 保持中の画像だけを数える。装置ごとの余白や、手放してから破棄を待つ画像は含めない。 */
        GridSimulationMemoryState GetMemoryState() const;

        /** 同名の領域は置き換える。単独で上限を超える場合は登録せず、以前の登録を残す。 */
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
        void PlanMemory(const ViewRenderContext& context);
        void Prepare(const ViewRenderContext* context, RenderGraphBuilder* builder);
        void Execute(ViewRenderContext& context);

        GridSimulationMemorySettings m_MemorySettings;
        FrameResourceGeneration m_PreparedGeneration;
        // 領域を最後に更新した順番だけを比べる。資源の寿命やフレーム番号には使わない。
        uint64_t m_UpdateOrder = 0u;
        RHI::IDevice* m_Device = nullptr;
        RHI::SamplerPtr m_Sampler;
        Container::VariableArray<Container::TUniquePtr<Domain>> m_Domains;
    };
} // 名前空間 NorvesLib::Core::Rendering
