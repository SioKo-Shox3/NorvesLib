// 全体格子から流れ・日当たり・風当たり・土の深さを求め、タイルごとに ENV0 に書き出す。
#include "TerrainLayerRegistry.h"

#include "TerrainMasks.h"
#include "TerrainSpecInput.h"
#include "Asset/CookedTerrainFormat.h"

#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::AnsiString;
        using Core::Container::TUniquePtr;
        using Core::Container::VariableArray;
        using TerrainSpecInput::CheckObject;
        using TerrainSpecInput::ChildField;
        using TerrainSpecInput::FailField;
        using TerrainSpecInput::NumberField;
        using TerrainSpecInput::NumberRange;
        using TerrainSpecInput::ReadNumberFields;

        constexpr auto EnvironmentFormat = Core::Asset::CookedTexturePixelFormat::RGBA8UNorm;

        // 数値だけを持つ節では、読み取る項目の一覧をそのまま許可するキーの一覧に使う。
        template <size_t Count>
        bool ParseNumbers(const JsonValue& value, const AnsiString& field, const NumberField (&numbers)[Count],
                          const std::filesystem::path& path, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const char* keys[Count];
            for (size_t i = 0; i < Count; ++i)
            {
                keys[i] = numbers[i].Key;
            }
            return CheckObject(value, field, keys, Count, path, error) &&
                   ReadNumberFields(value, field, numbers, Count, path, error);
        }

        bool ParseEnvironment(const JsonValue& value, const std::filesystem::path& path,
                              TerrainEnvironmentRule& out, AnsiString& error)
        {
            const char* keys[] = {"latitude_deg", "north_azimuth_offset_deg", "wind_yaw_deg", "flow", "sun", "wind", "soil"};
            const NumberField angles[] =
            {
                {"latitude_deg", &out.LatitudeDeg},
                {"north_azimuth_offset_deg", &out.NorthAzimuthOffsetDeg},
                {"wind_yaw_deg", &out.WindYawDeg}
            };
            if (!CheckObject(value, "environment", keys, sizeof(keys) / sizeof(keys[0]), path, error) ||
                !ReadNumberFields(value, "environment", angles, sizeof(angles) / sizeof(angles[0]), path, error))
            {
                return false;
            }
            if (out.LatitudeDeg < -90.0 || out.LatitudeDeg > 90.0)
            {
                return FailField(path, "environment.latitude_deg", value.FindMember("latitude_deg"),
                                 "緯度は -90 度以上 90 度以下で指定してください。", error);
            }

            const NumberField flow[] =
            {
                {"ref_cells", &out.FlowRefCells, NumberRange::Positive}
            };
            const NumberField sun[] =
            {
                {"range", &out.SunRange, NumberRange::Positive},
                {"shadow_soft_deg", &out.SunShadowSoftDeg, NumberRange::NonNegative}
            };
            const NumberField wind[] =
            {
                {"blur_sigma_m", &out.WindBlurSigmaM, NumberRange::NonNegative},
                {"relief_full_m", &out.WindReliefFullM, NumberRange::Positive},
                {"relief_weight", &out.WindReliefWeight, NumberRange::NonNegative},
                {"slope_full_deg", &out.WindSlopeFullDeg, NumberRange::Positive},
                {"slope_weight", &out.WindSlopeWeight, NumberRange::NonNegative}
            };
            const JsonValue windValue = value.FindMember("wind");
            if (!ParseNumbers(value.FindMember("flow"), "environment.flow", flow, path, error) ||
                !ParseNumbers(value.FindMember("sun"), "environment.sun", sun, path, error) ||
                !ParseNumbers(windValue, "environment.wind", wind, path, error))
            {
                return false;
            }
            if (out.WindSlopeFullDeg > 90.0)
            {
                return FailField(path, "environment.wind.slope_full_deg", windValue.FindMember("slope_full_deg"),
                                 "傾斜は 0 度より大きく 90 度以下で指定してください。", error);
            }

            const NumberField soil[] =
            {
                {"blur_sigma_m", &out.SoilBlurSigmaM, NumberRange::NonNegative},
                {"concave_full_m", &out.SoilConcaveFullM, NumberRange::Positive},
                {"slope_start_deg", &out.SoilSlopeStartDeg},
                {"slope_zero_deg", &out.SoilSlopeZeroDeg}
            };
            const JsonValue soilValue = value.FindMember("soil");
            if (!ParseNumbers(soilValue, "environment.soil", soil, path, error))
            {
                return false;
            }
            if (out.SoilSlopeZeroDeg <= out.SoilSlopeStartDeg)
            {
                const char* key = soilValue.FindMember("slope_zero_deg").IsValid() ? "slope_zero_deg" : "slope_start_deg";
                return FailField(path, ChildField("environment.soil", key), soilValue.FindMember(key),
                                 "slope_zero_deg を slope_start_deg より大きくしてください。", error);
            }
            return true;
        }

        class TerrainEnvironmentLayer final : public ITerrainLayer
        {
        public:
            bool ParseSpec(const TerrainLayerSpecContext& context, const JsonValue& section, AnsiString& error) override
            {
                return ParseEnvironment(section, context.SpecPath, m_Rule, error);
            }

            bool Compute(TerrainLayerComputeContext& context, AnsiString& error) override
            {
                using Field = TerrainGridField;
                auto& grid = context.Grid;
                TerrainEnvironmentFields fields;
                if (!grid.EnsureFlow(error) ||
                    !ComputeTerrainEnvironment(grid.GetHeights(), grid.GetCellSizeM(), m_Rule,
                                               grid.GetField(Field::FlowAccumulation), fields, error))
                {
                    return false;
                }
                m_Rgba = std::move(fields.Rgba);
                return grid.PublishField(Field::SunExposure, std::move(fields.SunExposure), error) &&
                       grid.PublishField(Field::WindExposure, std::move(fields.WindExposure), error) &&
                       grid.PublishField(Field::SoilDepth, std::move(fields.SoilDepth), error);
            }

            void GetOutputs(VariableArray<TerrainLayerOutput>& out) const override
            {
                namespace Terrain = Core::Asset::CookedTerrainFormatV0;
                out.push_back({Terrain::EnvironmentLayerFourCC, EnvironmentFormat, Terrain::EnvironmentSemantic});
            }

            bool CutTile(size_t outputIndex, const TerrainLayerTile& tile, VariableArray<uint8_t>& outBytes,
                         AnsiString& error) const override
            {
                if (outputIndex != 0)
                {
                    error = "環境の出力番号が範囲外です。";
                    return false;
                }
                return CutTerrainLayerTile8(tile, m_Rgba, EnvironmentFormat, outBytes, error);
            }

        private:
            TerrainEnvironmentRule m_Rule;
            VariableArray<uint8_t> m_Rgba;
        };

        TUniquePtr<ITerrainLayer> CreateTerrainEnvironmentLayer()
        {
            return Core::Container::MakeUnique<TerrainEnvironmentLayer>();
        }
    } // namespace

    extern const TerrainLayerRegistration TerrainEnvironmentLayerRegistration =
    {
        "environment", "environment", TerrainLayerStage::Environment, CreateTerrainEnvironmentLayer
    };
} // namespace NorvesLib::Tools::AssetCook
