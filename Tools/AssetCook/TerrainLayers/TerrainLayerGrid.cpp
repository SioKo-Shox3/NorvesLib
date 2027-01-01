// 標本を検査してから格子に移し、公開後の上書きと段の逆行を防ぐ。
#include "TerrainLayerGrid.h"

#include "TerrainMasks.h"

#include <cmath>
#include <cstdio>
#include <new>
#include <stdexcept>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;

    namespace
    {
        constexpr const char* FieldNames[] =
        {
            "FilledHeightM", "FlowAccumulation", "Wetness", "DryGrass", "Road", "Rock", "WaterSurfaceM",
            "WaterDepthM", "WaterDistanceM", "Hole", "SunExposure", "WindExposure", "SoilDepth", "Protection", "GrassDensity", "NoTrail"
        };
        static_assert(sizeof(FieldNames) / sizeof(FieldNames[0]) == static_cast<size_t>(TerrainGridField::Count));

        bool ValidateSamples(const char* name, uint32_t width, uint32_t height, Span<const double> values, AnsiString& error)
        {
            const uint64_t count = static_cast<uint64_t>(width) * height;
            char message[256];
            if (values.size() != count)
            {
                // 足りない場合は最初の欠落位置、多い場合は最初の余分な位置を示す。
                const size_t index = values.size() < count ? values.size() : static_cast<size_t>(count);
                std::snprintf(message, sizeof(message), "%s は %zu 標本です。%u×%u の格子と最初に食い違う位置は (x=%zu, z=%zu) です。",
                              name, values.size(), width, height, index % width, index / width);
                error = message;
                return false;
            }
            for (size_t i = 0; i < values.size(); ++i)
            {
                if (!std::isfinite(values[i]))
                {
                    std::snprintf(message, sizeof(message), "%s の標本 (x=%zu, z=%zu) が有限値ではありません。",
                                  name, i % width, i / width);
                    error = message;
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool TerrainLayerGrid::Initialize(TerrainHeightGrid&& heights, double cellSizeM, AnsiString& error)
    try
    {
        if (m_Heights.Width != 0)
        {
            error = "地形の格子は初期化済みです。";
            return false;
        }
        if (heights.Width < 2 || heights.Height < 2 || !std::isfinite(cellSizeM) || cellSizeM <= 0.0)
        {
            error = "格子の幅と高さを 2 標本以上、標本間隔を正の有限値にしてください。";
            return false;
        }
        if (!ValidateSamples("HeightsM", heights.Width, heights.Height, heights.HeightsM, error))
        {
            return false;
        }
        m_Heights = std::move(heights);
        m_CellSizeM = cellSizeM;
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "格子の初期化に必要なメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "格子の大きさが格納上限を超えました。";
        return false;
    }

    const TerrainHeightGrid& TerrainLayerGrid::GetHeights() const noexcept
    {
        return m_Heights;
    }

    double TerrainLayerGrid::GetCellSizeM() const noexcept
    {
        return m_CellSizeM;
    }

    bool TerrainLayerGrid::HasField(TerrainGridField field) const noexcept
    {
        return !GetField(field).empty();
    }

    Span<const double> TerrainLayerGrid::GetField(TerrainGridField field) const noexcept
    {
        if (field >= TerrainGridField::Count)
        {
            return {};
        }
        return m_Fields[static_cast<size_t>(field)];
    }

    bool TerrainLayerGrid::BeginStage(TerrainLayerStage stage, AnsiString& error)
    {
        if (m_Heights.Width == 0 || stage >= TerrainLayerStage::Count ||
            (m_Stage != TerrainLayerStage::Count && stage <= m_Stage))
        {
            error = "格子を初期化し、地形の各段を昇順に一度ずつ実行してください。";
            return false;
        }
        m_Stage = stage;
        return true;
    }

    bool TerrainLayerGrid::PublishField(TerrainGridField field, VariableArray<double>&& values, AnsiString& error)
    try
    {
        if (m_Heights.Width == 0 || field >= TerrainGridField::Count)
        {
            error = "初期化済みの格子と有効な値の種類を指定してください。";
            return false;
        }
        const size_t index = static_cast<size_t>(field);
        if (HasField(field))
        {
            error = AnsiString(FieldNames[index]) + " は公開済みです。上書きできません。";
            return false;
        }
        if (!ValidateSamples(FieldNames[index], m_Heights.Width, m_Heights.Height, values, error))
        {
            return false;
        }
        m_Fields[index] = std::move(values);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "格子の値を公開するメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "格子の値が配列の格納上限を超えました。";
        return false;
    }

    bool TerrainLayerGrid::ReplaceHeights(VariableArray<double>&& heightsM, AnsiString& error)
    try
    {
        if (m_Stage != TerrainLayerStage::Shape && m_Stage != TerrainLayerStage::WaterCarve)
        {
            error = "高さを変更できるのは地形の形を作る段と水域を彫る段だけです。";
            return false;
        }
        if (HasField(TerrainGridField::FilledHeightM) || HasField(TerrainGridField::FlowAccumulation))
        {
            error = "窪地を埋めた高さか流れの集積を公開した後は、高さを変更できません。";
            return false;
        }
        if (!ValidateSamples("HeightsM", m_Heights.Width, m_Heights.Height, heightsM, error))
        {
            return false;
        }
        m_Heights.HeightsM = std::move(heightsM);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "高さを変更するメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "高さの配列が格納上限を超えました。";
        return false;
    }

    bool TerrainLayerGrid::EnsureFlow(AnsiString& error)
    try
    {
        auto& flow = m_Fields[static_cast<size_t>(TerrainGridField::FlowAccumulation)];
        auto& filled = m_Fields[static_cast<size_t>(TerrainGridField::FilledHeightM)];
        if (!flow.empty() && !filled.empty())
        {
            return true;
        }

        // 計算が完了するまで格子に触れず、すでに公開された値はそのまま使う。
        VariableArray<double> accumulation;
        VariableArray<double> filledHeightsM;
        if (!ComputeTerrainFlow(m_Heights, accumulation, filledHeightsM, error))
        {
            return false;
        }
        if (flow.empty())
        {
            flow = std::move(accumulation);
        }
        if (filled.empty())
        {
            filled = std::move(filledHeightsM);
        }
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "地形の流れを求めるメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "地形の流れが配列の格納上限を超えました。";
        return false;
    }
} // namespace NorvesLib::Tools::AssetCook
