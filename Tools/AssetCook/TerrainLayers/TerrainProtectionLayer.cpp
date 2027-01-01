// 保護領域から凍結の強さを PRT0 に焼き、実行時に読む領域の一覧を作る。
#include "TerrainLayerRegistry.h"

#include "TerrainSpecInput.h"
#include "Asset/CookedTerrainFormat.h"
#include "Text/JsonWriter.h"
#include "Vegetation/ProtectionTerrainData.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::JsonValue;
        using Core::JsonWriter;
        using Core::Container::AnsiString;
        using Core::Container::TUniquePtr;
        using Core::Container::VariableArray;
        namespace Vegetation = Core::Vegetation;

        constexpr auto ProtectionFormat = Core::Asset::CookedTexturePixelFormat::R8UNorm;

        // 検査済みの値を記述順に写す。角度はラジアンに換算する前の値を使う。
        void WriteRegionValue(JsonWriter& writer, const char* key, const JsonValue& value)
        {
            if (value.IsObject())
            {
                writer.BeginObject();
                for (size_t i = 0; i < value.GetObjectSize(); ++i)
                {
                    WriteRegionValue(writer, value.GetMemberName(i).c_str(), value.GetMemberValue(i));
                }
                writer.EndObject();
            }
            else if (value.IsArray())
            {
                if (key)
                {
                    writer.BeginArray(key);
                }
                else
                {
                    writer.BeginArray();
                }
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    WriteRegionValue(writer, nullptr, value.GetArrayElement(i));
                }
                writer.EndArray();
            }
            else if (value.IsString())
            {
                writer.WriteString(key, value.AsString());
            }
            else if (!key)
            {
                writer.WriteNumberElement(value.AsNumber());
            }
            else if (value.IsIntegerLiteral() && value.AsNumber() >= -0x1p63 && value.AsNumber() < 0x1p63)
            {
                writer.WriteInt64(key, value.AsInt64());
            }
            else
            {
                writer.WriteNumber(key, value.AsNumber());
            }
        }

        class TerrainProtectionLayer final : public ITerrainLayer
        {
        public:
            bool ParseSpec(const TerrainLayerSpecContext& context, const JsonValue& section, AnsiString& error) override
            {
                const char* keys[] = {"regions"};
                if (!TerrainSpecInput::CheckObject(section, "protection", keys, 1, context.SpecPath, error))
                {
                    return false;
                }
                const auto regions = section.FindMember("regions");
                if (!Vegetation::ParseProtectionRegions(regions, m_Regions, error))
                {
                    error = "地形スペック「" + TerrainSpecInput::DescribePath(context.SpecPath) + "」の protection." + error;
                    return false;
                }

                // 実行時も両方の段階の優先度を比べるので、凍結の領域も一覧に残す。
                JsonWriter writer;
                writer.BeginObject();
                writer.WriteString("format", Vegetation::ProtectionRegionListFormat);
                WriteRegionValue(writer, "regions", regions);
                writer.EndObject();
                if (!writer.IsComplete())
                {
                    return TerrainSpecInput::FailField(context.SpecPath, "protection.regions", regions,
                                                       "保護領域の一覧を JSON に書き出せません。", error);
                }
                const auto json = writer.ToString();
                m_RegionList.assign(json.begin(), json.end());
                VariableArray<Vegetation::ProtectionRegion> restored;
                if (!Vegetation::ParseProtectionRegionList(m_RegionList, restored, error))
                {
                    error = "地形スペック「" + TerrainSpecInput::DescribePath(context.SpecPath) + "」の protection." + error;
                    return false;
                }
                if (restored != m_Regions)
                {
                    return TerrainSpecInput::FailField(context.SpecPath, "protection.regions", regions,
                                                       "一覧を読み直した結果が元の保護領域と一致しません。", error);
                }
                return true;
            }

            bool Compute(TerrainLayerComputeContext& context, AnsiString& error) override
            {
                Vegetation::ProtectionRegionSet regions;
                bool bHasNoTrail = false;
                for (const auto& region : m_Regions)
                {
                    if (regions.Add(region) == Vegetation::InvalidProtectionRegionId)
                    {
                        error = "保護領域を登録できません。";
                        return false;
                    }
                    bHasNoTrail |= region.Stage == Vegetation::ProtectionStage::NoTrail;
                }

                const auto& grid = context.Grid.GetHeights();
                const double cell = context.Grid.GetCellSizeM();
                const size_t count = grid.HeightsM.size();
                VariableArray<double> freeze(count);
                VariableArray<double> noTrail(bHasNoTrail ? count : 0);
                m_Freeze.resize(count);
                for (uint32_t iz = 0; iz < grid.Height; ++iz)
                {
                    const float z = static_cast<float>(iz * cell);
                    for (uint32_t ix = 0; ix < grid.Width; ++ix)
                    {
                        const size_t index = static_cast<size_t>(iz) * grid.Width + ix;
                        const auto sample = regions.Sample(static_cast<float>(ix * cell), z);
                        freeze[index] = sample.Freeze;
                        m_Freeze[index] = static_cast<uint8_t>(std::round(sample.Freeze * 255.0));
                        if (bHasNoTrail)
                        {
                            noTrail[index] = sample.NoTrail;
                        }
                    }
                }
                context.ProtectionRegionList = std::move(m_RegionList);
                return context.Grid.PublishField(TerrainGridField::Protection, std::move(freeze), error) &&
                       (!bHasNoTrail || context.Grid.PublishField(TerrainGridField::NoTrail, std::move(noTrail), error));
            }

            void GetOutputs(VariableArray<TerrainLayerOutput>& out) const override
            {
                namespace Terrain = Core::Asset::CookedTerrainFormatV0;
                out.push_back({Terrain::ProtectionLayerFourCC, ProtectionFormat, Terrain::ProtectionSemantic});
            }

            bool CutTile(size_t outputIndex, const TerrainLayerTile& tile, VariableArray<uint8_t>& outBytes,
                         AnsiString& error) const override
            {
                if (outputIndex != 0)
                {
                    error = "保護の出力番号が範囲外です。";
                    return false;
                }
                return CutTerrainLayerTile8(tile, m_Freeze, ProtectionFormat, outBytes, error);
            }

        private:
            VariableArray<Vegetation::ProtectionRegion> m_Regions;
            VariableArray<uint8_t> m_RegionList;
            VariableArray<uint8_t> m_Freeze;
        };

        TUniquePtr<ITerrainLayer> CreateTerrainProtectionLayer()
        {
            return Core::Container::MakeUnique<TerrainProtectionLayer>();
        }
    } // namespace

    extern const TerrainLayerRegistration TerrainProtectionLayerRegistration =
    {
        "protection", "protection", TerrainLayerStage::Protection, CreateTerrainProtectionLayer
    };
} // namespace NorvesLib::Tools::AssetCook
