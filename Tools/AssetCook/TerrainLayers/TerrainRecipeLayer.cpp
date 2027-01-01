// 5 つの出力は recipe 節、ペイントの配列、湿りの値を共有する。
// 出力ごとにペイントを読むと source_hash に加える順序が変わるため、1 つの層で配列順に一度だけ読む。
#include "TerrainLayerRegistry.h"

#include "TerrainMasks.h"
#include "TerrainSpecInput.h"
#include "Asset/CookedTerrainFormat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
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
        using TerrainSpecInput::DescribePath;
        using TerrainSpecInput::FailField;
        using TerrainSpecInput::IndexedField;
        using TerrainSpecInput::NumberField;
        using TerrainSpecInput::NumberRange;
        using TerrainSpecInput::ReadNumberFields;
        using TerrainSpecInput::ReadSpecPath;
        using TerrainSpecInput::ReadText;

        bool ParseNoise(const JsonValue& value, const AnsiString& field, const std::filesystem::path& path,
                        TerrainNoiseRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const char* keys[] = {"amplitude", "scale_m"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"amplitude", &out.Amplitude, NumberRange::NonNegative},
                                            {"scale_m", &out.ScaleM, NumberRange::Positive}};
            return ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error);
        }

        bool ParseBand(const JsonValue& value, const AnsiString& field, const std::filesystem::path& path,
                       double defaultMin, double defaultMax, TerrainBandRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const char* keys[] = {"min", "max", "soft"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            out.bEnabled = true;
            out.Min = defaultMin;
            out.Max = defaultMax;
            const NumberField numbers[] = {{"min", &out.Min}, {"max", &out.Max}, {"soft", &out.Soft, NumberRange::NonNegative}};
            if (!ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error))
            {
                return false;
            }
            if (out.Max < out.Min)
            {
                const bool bHasMax = value.FindMember("max").IsValid();
                const char* key = bHasMax ? "max" : "min";
                return FailField(path, ChildField(field, key), value.FindMember(key),
                                 "min を max 以下にするか、max を min 以上にしてください。", error);
            }
            return true;
        }

        bool ParseWetness(const JsonValue& value, const std::filesystem::path& path, TerrainWetnessRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.wetness";
            const char* keys[] = {"flow_weight", "flow_ref_cells", "low_weight", "low_full_m", "low_zero_m",
                                  "concave_weight", "concave_full_per_m"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"flow_weight", &out.FlowWeight}, {"flow_ref_cells", &out.FlowRefCells, NumberRange::Positive},
                                            {"low_weight", &out.LowWeight}, {"low_full_m", &out.LowFullM},
                                            {"low_zero_m", &out.LowZeroM}, {"concave_weight", &out.ConcaveWeight},
                                            {"concave_full_per_m", &out.ConcaveFullPerM, NumberRange::Positive}};
            if (!ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error))
            {
                return false;
            }
            if (out.LowZeroM <= out.LowFullM)
            {
                const bool bHasZero = value.FindMember("low_zero_m").IsValid();
                const char* key = bHasZero ? "low_zero_m" : "low_full_m";
                return FailField(path, ChildField(field, key), value.FindMember(key),
                                 "low_zero_m を low_full_m より大きくしてください。", error);
            }
            return true;
        }

        bool ParsePuddle(const JsonValue& value, const std::filesystem::path& path, TerrainPuddleRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.puddle";
            const char* keys[] = {"blur_sigma_m", "blur_full_m", "blur_weight", "fill_full_m", "fill_weight",
                                  "flow_weight", "flow_ref_cells", "slope_start_deg", "slope_zero_deg", "noise"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"blur_sigma_m", &out.BlurSigmaM}, {"blur_full_m", &out.BlurFullM},
                                            {"blur_weight", &out.BlurWeight}, {"fill_full_m", &out.FillFullM},
                                            {"fill_weight", &out.FillWeight}, {"flow_weight", &out.FlowWeight},
                                            {"flow_ref_cells", &out.FlowRefCells}, {"slope_start_deg", &out.SlopeStartDeg},
                                            {"slope_zero_deg", &out.SlopeZeroDeg}};
            return ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error) &&
                   ParseNoise(value.FindMember("noise"), ChildField(field, "noise"), path, out.Noise, error);
        }

        bool ParseDryGrass(const JsonValue& value, const std::filesystem::path& path, TerrainDryGrassRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.dry_grass";
            const char* keys[] = {"base", "noise"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"base", &out.Base}};
            return ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error) &&
                   ParseNoise(value.FindMember("noise"), ChildField(field, "noise"), path, out.Noise, error);
        }

        bool ParseRock(const JsonValue& value, const std::filesystem::path& path, TerrainRockRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.rock";
            const char* keys[] = {"slope_start_deg", "slope_full_deg"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"slope_start_deg", &out.SlopeStartDeg}, {"slope_full_deg", &out.SlopeFullDeg}};
            if (!ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error))
            {
                return false;
            }
            if (out.SlopeFullDeg <= out.SlopeStartDeg)
            {
                const bool bHasFull = value.FindMember("slope_full_deg").IsValid();
                const char* key = bHasFull ? "slope_full_deg" : "slope_start_deg";
                return FailField(path, ChildField(field, key), value.FindMember(key),
                                 "slope_full_deg を slope_start_deg より大きくしてください。", error);
            }
            return true;
        }

        bool ParseSplat(const JsonValue& value, const std::filesystem::path& path, TerrainRecipe& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.splat";
            const char* keys[] = {"layers"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const JsonValue layers = value.FindMember("layers");
            if (!layers.IsValid())
            {
                return true;
            }
            const AnsiString layersField = ChildField(field, "layers");
            if (!layers.IsArray() || layers.GetArraySize() > 8)
            {
                return FailField(path, layersField, layers, "0 個以上 8 個以下の層の配列を指定してください。", error);
            }
            for (size_t i = 0; i < layers.GetArraySize(); ++i)
            {
                const JsonValue layer = layers.GetArrayElement(i);
                const AnsiString layerField = IndexedField(layersField, i);
                const char* layerKeys[] = {"name", "weight", "slope_deg", "height_m", "wetness", "noise"};
                if (!CheckObject(layer, layerField, layerKeys, sizeof(layerKeys) / sizeof(layerKeys[0]), path, error))
                {
                    return false;
                }
                TerrainSplatLayerRule rule;
                const JsonValue nameValue = layer.FindMember("name");
                const AnsiString nameField = ChildField(layerField, "name");
                if (!ReadText(nameValue, path, nameField.c_str(), rule.Name, error))
                {
                    return false;
                }
                bool bValidName = rule.Name.size() <= 24;
                for (char character : rule.Name)
                {
                    if (!((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '_'))
                    {
                        bValidName = false;
                        break;
                    }
                }
                if (!bValidName)
                {
                    return FailField(path, nameField, nameValue, "名前を英小文字・数字・アンダースコアだけの 1 以上 24 以下の文字数にしてください。", error);
                }
                for (const TerrainSplatLayerRule& previous : out.SplatLayers)
                {
                    if (previous.Name == rule.Name)
                    {
                        return FailField(path, nameField, nameValue, "層の名前が重複しています。異なる名前を指定してください。", error);
                    }
                }
                const NumberField numbers[] = {{"weight", &rule.Weight, NumberRange::NonNegative}};
                if (!ReadNumberFields(layer, layerField, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error) ||
                    !ParseBand(layer.FindMember("slope_deg"), ChildField(layerField, "slope_deg"), path, 0.0, 90.0, rule.SlopeDeg, error) ||
                    !ParseBand(layer.FindMember("height_m"), ChildField(layerField, "height_m"), path, -1e9, 1e9, rule.HeightM, error) ||
                    !ParseBand(layer.FindMember("wetness"), ChildField(layerField, "wetness"), path, 0.0, 1.0, rule.Wetness, error) ||
                    !ParseNoise(layer.FindMember("noise"), ChildField(layerField, "noise"), path, rule.Noise, error))
                {
                    return false;
                }
                out.SplatLayers.push_back(std::move(rule));
            }
            return true;
        }

        bool ParseGrassDensity(const JsonValue& value, const std::filesystem::path& path, TerrainGrassDensityRule& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.grass_density";
            const char* keys[] = {"base", "slope_start_deg", "slope_zero_deg", "wet_start", "wet_zero", "road_suppress", "rock_suppress"};
            if (!CheckObject(value, field, keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            const NumberField numbers[] = {{"base", &out.Base}, {"slope_start_deg", &out.SlopeStartDeg},
                                            {"slope_zero_deg", &out.SlopeZeroDeg}, {"wet_start", &out.WetStart},
                                            {"wet_zero", &out.WetZero}, {"road_suppress", &out.RoadSuppress, NumberRange::Unit},
                                            {"rock_suppress", &out.RockSuppress, NumberRange::Unit}};
            if (!ReadNumberFields(value, field, numbers, sizeof(numbers) / sizeof(numbers[0]), path, error))
            {
                return false;
            }
            if (out.SlopeZeroDeg <= out.SlopeStartDeg)
            {
                const bool bHasZero = value.FindMember("slope_zero_deg").IsValid();
                const char* key = bHasZero ? "slope_zero_deg" : "slope_start_deg";
                return FailField(path, ChildField(field, key), value.FindMember(key),
                                 "slope_zero_deg を slope_start_deg より大きくしてください。", error);
            }
            if (out.WetZero <= out.WetStart)
            {
                const bool bHasZero = value.FindMember("wet_zero").IsValid();
                const char* key = bHasZero ? "wet_zero" : "wet_start";
                return FailField(path, ChildField(field, key), value.FindMember(key),
                                 "wet_zero を wet_start より大きくしてください。", error);
            }
            return true;
        }

        bool ParsePaints(const JsonValue& value, const std::filesystem::path& path, TerrainRecipe& out, AnsiString& error)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const AnsiString field = "recipe.paint";
            if (!value.IsArray())
            {
                return FailField(path, field, value, "ペイントの配列を指定してください。", error);
            }
            for (size_t i = 0; i < value.GetArraySize(); ++i)
            {
                const JsonValue paint = value.GetArrayElement(i);
                const AnsiString paintField = IndexedField(field, i);
                const char* keys[] = {"target", "path", "mode"};
                if (!CheckObject(paint, paintField, keys, sizeof(keys) / sizeof(keys[0]), path, error))
                {
                    return false;
                }
                TerrainPaintRule rule;
                const JsonValue targetValue = paint.FindMember("target");
                if (targetValue.IsValid())
                {
                    const AnsiString targetField = ChildField(paintField, "target");
                    AnsiString target;
                    if (!ReadText(targetValue, path, targetField.c_str(), target, error))
                    {
                        return false;
                    }
                    if (target == "wetness")
                    {
                        rule.Target = TerrainPaintTarget::Wetness;
                    }
                    else if (target == "dry_grass")
                    {
                        rule.Target = TerrainPaintTarget::DryGrass;
                    }
                    else if (target == "road")
                    {
                        rule.Target = TerrainPaintTarget::Road;
                    }
                    else if (target == "rock")
                    {
                        rule.Target = TerrainPaintTarget::Rock;
                    }
                    else if (target == "grass_density")
                    {
                        rule.Target = TerrainPaintTarget::GrassDensity;
                    }
                    else if (target == "puddle")
                    {
                        rule.Target = TerrainPaintTarget::Puddle;
                    }
                    else
                    {
                        bool bFound = false;
                        constexpr char Prefix[] = "splat.";
                        if (target.size() > sizeof(Prefix) - 1 && std::memcmp(target.data(), Prefix, sizeof(Prefix) - 1) == 0)
                        {
                            for (size_t k = 0; k < out.SplatLayers.size(); ++k)
                            {
                                const AnsiString& name = out.SplatLayers[k].Name;
                                if (target.size() == sizeof(Prefix) - 1 + name.size() &&
                                    std::memcmp(target.data() + sizeof(Prefix) - 1, name.data(), name.size()) == 0)
                                {
                                    rule.Target = TerrainPaintTarget::Splat;
                                    rule.SplatLayerIndex = static_cast<uint32_t>(k);
                                    bFound = true;
                                    break;
                                }
                            }
                        }
                        if (!bFound)
                        {
                            return FailField(path, targetField, targetValue,
                                             "wetness・dry_grass・road・rock・grass_density・puddle、または存在する splat.<層名> を指定してください。", error);
                        }
                    }
                }
                const JsonValue modeValue = paint.FindMember("mode");
                if (modeValue.IsValid())
                {
                    const AnsiString modeField = ChildField(paintField, "mode");
                    AnsiString mode;
                    if (!ReadText(modeValue, path, modeField.c_str(), mode, error))
                    {
                        return false;
                    }
                    if (mode == "override")
                    {
                        rule.Mode = TerrainPaintMode::Override;
                    }
                    else if (mode == "multiply")
                    {
                        rule.Mode = TerrainPaintMode::Multiply;
                    }
                    else
                    {
                        return FailField(path, modeField, modeValue, "override または multiply を指定してください。", error);
                    }
                }
                if (!ReadSpecPath(paint.FindMember("path"), path, ChildField(paintField, "path"), rule.Path, error))
                {
                    return false;
                }
                out.Paints.push_back(std::move(rule));
            }
            return true;
        }

        bool ParseRecipe(const JsonValue& value, const std::filesystem::path& path, TerrainRecipe& out, AnsiString& error)
        {
            const char* keys[] = {"wetness", "dry_grass", "rock", "splat", "grass_density", "puddle", "paint"};
            if (!CheckObject(value, "recipe", keys, sizeof(keys) / sizeof(keys[0]), path, error))
            {
                return false;
            }
            return ParseWetness(value.FindMember("wetness"), path, out.Wetness, error) &&
                   ParseDryGrass(value.FindMember("dry_grass"), path, out.DryGrass, error) &&
                   ParseRock(value.FindMember("rock"), path, out.Rock, error) &&
                   ParseSplat(value.FindMember("splat"), path, out, error) &&
                   ParseGrassDensity(value.FindMember("grass_density"), path, out.GrassDensity, error) &&
                   ParsePuddle(value.FindMember("puddle"), path, out.Puddle, error) &&
                   ParsePaints(value.FindMember("paint"), path, out, error);
        }

        bool PublishMaskFields(TerrainLayerGrid& grid, TerrainMaskIntermediates& values, AnsiString& error)
        {
            // EnsureFlow の後は高さが変わらないので、公開済みの流れと埋めた高さをそのまま使う。
            using Field = TerrainGridField;
            return (grid.HasField(Field::FlowAccumulation) ||
                    grid.PublishField(Field::FlowAccumulation, std::move(values.FlowAccumulation), error)) &&
                   (grid.HasField(Field::FilledHeightM) ||
                    grid.PublishField(Field::FilledHeightM, std::move(values.FilledHeightsM), error)) &&
                   grid.PublishField(Field::Wetness, std::move(values.Wetness), error) &&
                   grid.PublishField(Field::DryGrass, std::move(values.DryGrass), error) &&
                   grid.PublishField(Field::Road, std::move(values.Road), error) &&
                   grid.PublishField(Field::Rock, std::move(values.Rock), error) &&
                   grid.PublishField(Field::GrassDensity, std::move(values.GrassDensity), error);
        }

        AnsiString SplatSemantic(const VariableArray<AnsiString>& names, size_t firstLayer)
        {
            AnsiString semantic = TerrainSplatSemanticPrefix;
            const size_t endLayer = std::min(firstLayer + 4, names.size());
            for (size_t index = firstLayer; index < endLayer; ++index)
            {
                if (index != firstLayer)
                {
                    semantic.push_back(',');
                }
                semantic.append(names[index]);
            }
            return semantic;
        }

        class TerrainRecipeLayer final : public ITerrainLayer
        {
        public:
            bool ParseSpec(const TerrainLayerSpecContext& context, const JsonValue& section, AnsiString& error) override
            {
                return ParseRecipe(section, context.SpecPath, m_Recipe, error);
            }

            bool Compute(TerrainLayerComputeContext& context, AnsiString& error) override
            {
                const auto& heights = context.Grid.GetHeights();
                VariableArray<TerrainPaintImage> paints;
                paints.reserve(m_Recipe.Paints.size());
                for (const TerrainPaintRule& rule : m_Recipe.Paints)
                {
                    VariableArray<uint8_t> bytes;
                    if (!context.Inputs.Read(rule.Path, bytes, error))
                    {
                        return false;
                    }
                    TerrainPaintImage image;
                    if (!DecodeTerrainPaintPng(bytes, context.bFlipZ, image, error))
                    {
                        error = AnsiString("ペイント画像「") + DescribePath(rule.Path) + "」を取り込めません。" + error;
                        return false;
                    }
                    if (image.Width != heights.Width || image.Height != heights.Height)
                    {
                        char detail[192];
                        std::snprintf(detail, sizeof(detail), "は %u×%u 標本です。高さ格子と同じ %u×%u 標本にしてください。",
                                      image.Width, image.Height, heights.Width, heights.Height);
                        error = AnsiString("ペイント画像「") + DescribePath(rule.Path) + "」" + detail;
                        return false;
                    }
                    paints.push_back(std::move(image));
                }

                TerrainMaskFields fields;
                TerrainMaskIntermediates values;
                if (!ComputeTerrainMasks(heights, context.Grid.GetCellSizeM(), context.Seed, m_Recipe,
                                         paints, fields, error, 0, &values) ||
                    !PublishMaskFields(context.Grid, values, error))
                {
                    return false;
                }
                SetOutputs(std::move(fields));
                return true;
            }

            void GetOutputs(VariableArray<TerrainLayerOutput>& out) const override
            {
                for (const auto& output : m_Outputs)
                {
                    out.push_back(output.Description);
                }
            }

            bool CutTile(size_t outputIndex, const TerrainLayerTile& tile, VariableArray<uint8_t>& outBytes,
                         AnsiString& error) const override
            {
                if (outputIndex >= m_Outputs.size())
                {
                    error = "recipe の出力番号が範囲外です。";
                    return false;
                }
                const auto& output = m_Outputs[outputIndex];
                return CutTerrainLayerTile8(tile, output.Pixels, output.Description.PixelFormat, outBytes, error);
            }

        private:
            // splat の層数によって出力番号が変わるので、宣言と切り出し元の画素を組にして保持する。
            struct Output
            {
                TerrainLayerOutput Description;
                VariableArray<uint8_t> Pixels;
            };

            void SetOutputs(TerrainMaskFields&& fields)
            {
                using Format = Core::Asset::CookedTexturePixelFormat;
                namespace Terrain = Core::Asset::CookedTerrainFormatV0;
                m_Outputs.clear();
                m_Outputs.reserve(5);
                m_Outputs.push_back({{TerrainMaskLayerFourCC, Format::RGBA8UNorm, TerrainMaskSemantic},
                                     std::move(fields.MaskRgba)});
                const auto& names = fields.SplatLayerNames;
                if (!names.empty())
                {
                    m_Outputs.push_back({{TerrainSplat0LayerFourCC, Format::RGBA8UNorm, SplatSemantic(names, 0)},
                                         std::move(fields.Splat0Rgba)});
                }
                if (names.size() > 4)
                {
                    m_Outputs.push_back({{TerrainSplat1LayerFourCC, Format::RGBA8UNorm, SplatSemantic(names, 4)},
                                         std::move(fields.Splat1Rgba)});
                }
                m_Outputs.push_back({{TerrainGrassLayerFourCC, Format::R8UNorm, TerrainGrassSemantic},
                                     std::move(fields.GrassR8)});
                m_Outputs.push_back({{Terrain::PuddleLayerFourCC, Format::R8UNorm, Terrain::PuddleSemantic},
                                     std::move(fields.PuddleR8)});
            }

            TerrainRecipe m_Recipe;
            VariableArray<Output> m_Outputs;
        };

        TUniquePtr<ITerrainLayer> CreateTerrainRecipeLayer()
        {
            return Core::Container::MakeUnique<TerrainRecipeLayer>();
        }
    } // namespace

    extern const TerrainLayerRegistration TerrainRecipeLayerRegistration =
    {
        "recipe", "recipe", TerrainLayerStage::Surface, CreateTerrainRecipeLayer
    };
} // namespace NorvesLib::Tools::AssetCook
