#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/SkyOcclusion.h"
#include "Vegetation/DrynessMap.h"

#include <cstdint>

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

    /** @brief GameThread 専用の草の場の登録先。場の所有権は登録した側が持つ。 */
    class Vegetation
    {
    public:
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
        /** @brief World のチャンネルの dt（ポーズとヒットストップに従う）で進める。 */
        void Tick(float worldDeltaSeconds);
        /** @brief GameThread で変更時だけ草と下草の描画データを公開する。未登録なら草は null、下草は削除する。 */
        void PublishRenderData(Rendering::RenderWorld& renderWorld);
        /** @brief 毎フレーム GameThread で呼ぶ。焦点の XZ に近い順に GPU の上限まで源を選び、描画へ渡す（0 件でも渡す）。 */
        void PublishDrynessSources(Rendering::RenderWorld& renderWorld, float focusX, float focusZ);

    private:
        struct Undergrowth
        {
            Rendering::SkyOcclusionFieldLayout Layout;
            Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel> Texels;
            bool bValid = false;
        };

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
