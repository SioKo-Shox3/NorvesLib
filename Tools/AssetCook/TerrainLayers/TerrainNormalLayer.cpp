// 高さ格子全体から法線を求め、タイルごとに RG8 で書き出す。
#include "TerrainLayerRegistry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Asset::CookedTexturePixelFormat;
        using Core::Container::AnsiString;
        using Core::Container::TUniquePtr;
        using Core::Container::VariableArray;

        // 世界座標の単位法線の x・z を格納する。上向きの y は sqrt(max(0, 1 - x² - z²)) で復元できる。
        constexpr Core::Asset::AssetPackageFourCC TerrainNormalLayerFourCC = Core::Asset::MakeAssetPackageFourCC('N', 'R', 'M', '0');
        constexpr const char* TerrainNormalSemantic = "normal.world.xz";
        constexpr auto TerrainNormalFormat = CookedTexturePixelFormat::RG8UNorm;

        uint8_t EncodeNormalComponent(double value)
        {
            return static_cast<uint8_t>(std::clamp(std::round((value * 0.5 + 0.5) * 255.0), 0.0, 255.0));
        }

        class TerrainNormalLayer final : public ITerrainLayer
        {
        public:
            bool ParseSpec(const TerrainLayerSpecContext&, const Core::JsonValue&, AnsiString&) override
            {
                return true;
            }

            bool Compute(TerrainLayerComputeContext& context, AnsiString& error) override
            {
                const auto& grid = context.Grid.GetHeights();
                const double cell = context.Grid.GetCellSizeM();
                m_NormalsRg.resize(grid.HeightsM.size() * 2);

                // タイルの共有辺でも同じ法線を使う。格子の外端だけ片側の差分を取る。
                for (uint32_t z = 0; z < grid.Height; ++z)
                {
                    const uint32_t prevZ = z == 0 ? z : z - 1;
                    const uint32_t nextZ = z == grid.Height - 1 ? z : z + 1;
                    for (uint32_t x = 0; x < grid.Width; ++x)
                    {
                        const uint32_t prevX = x == 0 ? x : x - 1;
                        const uint32_t nextX = x == grid.Width - 1 ? x : x + 1;
                        const double dhdx = (grid.HeightsM[static_cast<size_t>(z) * grid.Width + nextX] -
                                             grid.HeightsM[static_cast<size_t>(z) * grid.Width + prevX]) /
                                            ((nextX - prevX) * cell);
                        const double dhdz = (grid.HeightsM[static_cast<size_t>(nextZ) * grid.Width + x] -
                                             grid.HeightsM[static_cast<size_t>(prevZ) * grid.Width + x]) /
                                            ((nextZ - prevZ) * cell);
                        const double length = std::sqrt(dhdx * dhdx + 1.0 + dhdz * dhdz);
                        if (!std::isfinite(length))
                        {
                            char message[256];
                            std::snprintf(message, sizeof(message),
                                          "標本 (x=%u, z=%u) で法線の長さが有限値になりません。高さと標本間隔を確認してください。", x, z);
                            error = message;
                            return false;
                        }
                        const size_t offset = (static_cast<size_t>(z) * grid.Width + x) * 2;
                        m_NormalsRg[offset] = EncodeNormalComponent(-dhdx / length);
                        m_NormalsRg[offset + 1] = EncodeNormalComponent(-dhdz / length);
                    }
                }
                return true;
            }

            void GetOutputs(VariableArray<TerrainLayerOutput>& out) const override
            {
                out.push_back({TerrainNormalLayerFourCC, TerrainNormalFormat, TerrainNormalSemantic});
            }

            bool CutTile(size_t outputIndex, const TerrainLayerTile& tile, VariableArray<uint8_t>& outBytes,
                         AnsiString& error) const override
            {
                if (outputIndex != 0)
                {
                    error = "法線の出力番号が範囲外です。";
                    return false;
                }
                return CutTerrainLayerTile8(tile, m_NormalsRg, TerrainNormalFormat, outBytes, error);
            }

        private:
            VariableArray<uint8_t> m_NormalsRg;
        };

        TUniquePtr<ITerrainLayer> CreateTerrainNormalLayer()
        {
            return Core::Container::MakeUnique<TerrainNormalLayer>();
        }
    } // namespace

    extern const TerrainLayerRegistration TerrainNormalLayerRegistration =
    {
        "normal", nullptr, TerrainLayerStage::Surface, CreateTerrainNormalLayer
    };
} // namespace NorvesLib::Tools::AssetCook
