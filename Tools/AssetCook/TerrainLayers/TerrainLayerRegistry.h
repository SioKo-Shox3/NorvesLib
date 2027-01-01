// 地形の層を登録順に作り、指定の段を順に実行する。
#pragma once

#include "TerrainLayer.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Tools::AssetCook
{
    struct TerrainLayerRegistration
    {
        const char* Name;
        const char* SpecKey; // ルート直下のキー。複数の層で共有でき、nullptr なら常に動く。
        TerrainLayerStage Stage;
        Core::Container::TUniquePtr<ITerrainLayer> (*Create)();
    };

    struct TerrainLayerInstance
    {
        const TerrainLayerRegistration* Registration;
        Core::Container::TUniquePtr<ITerrainLayer> Layer;
    };

    // 出力と、そのタイルを作る層との対応。層の所有者は TerrainLayerInstance。
    struct TerrainLayerOutputBinding
    {
        const ITerrainLayer* Layer;
        size_t OutputIndex;
        TerrainLayerOutput Output;
        const char* Name; // 出力元の登録名。書き出し時のエラーに使う。
    };

    using TerrainLayerRegistrations = Core::Container::VariableArray<const TerrainLayerRegistration*>;

    [[nodiscard]] bool AppendTerrainLayerRegistrations(TerrainLayerRegistrations& out, Core::Container::AnsiString& error);

    // 登録の実体は作成した層より長く保持する。JSON を参照するのは節の読み取り中だけ。
    [[nodiscard]] bool CreateTerrainLayers(Core::Container::Span<const TerrainLayerRegistration* const> registrations,
                                          const Core::JsonValue& root, const std::filesystem::path& specPath,
                                          double cellSizeM, uint32_t tileCells, Core::Container::VariableArray<TerrainLayerInstance>& out,
                                          Core::Container::AnsiString& error);

    // 両端を含む。Hole まで実行した後に recipe の計算を挟み、Environment から再開できる。
    [[nodiscard]] bool RunTerrainLayerStages(Core::Container::Span<const TerrainLayerInstance> layers,
                                            TerrainLayerStage first, TerrainLayerStage last,
                                            TerrainLayerComputeContext& context, Core::Container::AnsiString& error);

    // 段を移してもファイル内の順序が変わらないよう、出力は計算順によらず登録順に集める。
    [[nodiscard]] bool CollectTerrainLayerOutputs(Core::Container::Span<const TerrainLayerInstance> layers,
                                                 Core::Container::VariableArray<TerrainLayerOutputBinding>& out,
                                                 Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
