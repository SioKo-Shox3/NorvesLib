// 散布セルの乱数と位置を共有し、焼いた個体の位置と順位から元のセルを探す。
#pragma once

#include "Asset/CookedScatterFormat.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>

namespace NorvesLib::Core::Scatter
{
    [[nodiscard]] inline uint64_t MixScatterSeed(uint64_t value)
    {
        // splitmix64 の全単射で、入力の各ビットを決定的に拡散する。
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
        return value ^ (value >> 31);
    }

    [[nodiscard]] inline uint64_t ScatterSpeciesKey(const Container::AnsiString& name)
    {
        // 種表の番号ではなく名前のバイト列を FNV-1a64 にし、表の並べ替えに依存させない。
        uint64_t hash = Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis;
        for (char value : name)
        {
            hash ^= static_cast<uint8_t>(value);
            hash *= Asset::AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    struct ScatterCellRandom
    {
        double JitterX;
        double JitterZ;
        uint64_t Priority;
        double Acceptance;
        double Yaw;
        double Scale;
        uint64_t Rank;
        double Brightness;
    };

    [[nodiscard]] inline ScatterCellRandom EvaluateScatterCellRandom(uint64_t seed, uint64_t speciesKey,
                                                                    int64_t cellX, int64_t cellZ)
    {
        // 符号付きの座標を uint64 に移してから混ぜる。
        uint64_t state = MixScatterSeed(seed + 0x9e3779b97f4a7c15ull);
        state = MixScatterSeed(state ^ speciesKey);
        state = MixScatterSeed(state ^ static_cast<uint64_t>(cellX));
        state = MixScatterSeed(state ^ static_cast<uint64_t>(cellZ));
        const auto next = [&state]()
        {
            state += 0x9e3779b97f4a7c15ull;
            return MixScatterSeed(state);
        };
        const auto unit = [](uint64_t value)
        {
            // 上位 53 ビットを使い、丸めで 1 になるのを防ぐ。
            return static_cast<double>(value >> 11) * 0x1.0p-53;
        };

        // 焼いた個体と一致するよう、引く順と回数を固定する。
        ScatterCellRandom random;
        random.JitterX = unit(next());
        random.JitterZ = unit(next());
        random.Priority = next();
        random.Acceptance = unit(next());
        random.Yaw = unit(next());
        random.Scale = unit(next());
        random.Rank = next();
        random.Brightness = unit(next());
        return random;
    }

    // 最小間隔の省略時は、最大の拡大率での直径を使う。
    [[nodiscard]] inline double ResolveScatterMinSpacing(double spacing, double meshRadius, double scaleMax)
    {
        return spacing == 0.0 ? 2.0 * meshRadius * scaleMax : spacing;
    }

    [[nodiscard]] inline double ResolveScatterCellSize(double minSpacing)
    {
        constexpr double SqrtTwo = 1.4142135623730950488016887242097;
        return minSpacing / SqrtTwo;
    }

    [[nodiscard]] inline double ScatterCellPosition(double origin, int64_t cell, double jitter, double cellSize)
    {
        return origin + (static_cast<double>(cell) + jitter) * cellSize;
    }

    namespace ScatterCellDetail
    {
        struct SearchAxis
        {
            int64_t First;
            int64_t Last;
            double Tolerance;

            // 許容幅が大きいときは、端の一部しか重ならない行より先に中央を調べる。
            [[nodiscard]] int64_t CenterFirst(int64_t index) const
            {
                const int64_t middle = std::midpoint(First, Last);
                return index <= middle ? middle - (index - First) : index;
            }
        };

        [[nodiscard]] inline bool ResolveSearchAxis(double position, double origin, double cellSize,
                                                    double quantum, double relativeError, SearchAxis& axis)
        {
            // 復号誤差は q = チャンク幅 / 65535 以下。丸め前の距離は |位置 - 原点| + q 以下。
            // 許容幅は q + 距離の上限 × 間隔の相対誤差。世界座標の加減算などの丸めも見込む。
            const double distance = position - origin;
            const double roundoff = 8.0 * std::numeric_limits<double>::epsilon() *
                                    (std::abs(origin) + std::abs(distance) + quantum);
            axis.Tolerance = quantum + (std::abs(distance) + quantum + roundoff) * relativeError + roundoff;

            // セル境界への丸めで隣を落とさないよう、探索範囲だけを外側に広げる。
            const double extent = axis.Tolerance + roundoff;
            const double first = std::floor((distance - extent) / cellSize);
            const double last = std::floor((distance + extent) / cellSize);
            if (!std::isfinite(first) || !std::isfinite(last) || first < -0x1.0p63 || last >= 0x1.0p63)
            {
                return false;
            }
            axis.First = static_cast<int64_t>(first);
            axis.Last = static_cast<int64_t>(last);
            return true;
        }
    } // namespace ScatterCellDetail

    // 位置と Rank が一致するセルがただ一つのときだけ、出力を書き換える。
    [[nodiscard]] inline bool FindScatterCell(const Asset::CookedScatterData& data, uint32_t chunkIndex,
                                              uint32_t speciesIndex, uint32_t localIndex,
                                              int64_t& outCellX, int64_t& outCellZ, double specSpacing = 0.0)
    {
        constexpr size_t RecordSize = Asset::CookedScatterFormatV0::InstanceRecordSize;
        const auto bytes = data.GetInstances(chunkIndex, speciesIndex);
        if (localIndex >= bytes.size() / RecordSize)
        {
            return false;
        }
        const auto& chunk = data.Chunks[chunkIndex];
        const auto& species = data.Species[speciesIndex];
        // スペックがない呼び出しだけ、種表の丸め誤差を見込んで探す。
        const double spacing = specSpacing > 0.0 ? specSpacing : species.MinSpacingMeters;
        Asset::InstanceRecord16 record;
        Asset::ScatterInstanceValue value;
        if (chunk.ChunkX >= data.GridCountX || chunk.ChunkZ >= data.GridCountZ ||
            species.Name.empty() || !std::isfinite(spacing) || spacing <= 0.0 ||
            !Asset::ReadScatterInstance(bytes.subspan(localIndex * RecordSize, RecordSize), record) ||
            !Asset::DecodeScatterInstance(record, chunk, species, data.ChunkSizeMeters, data.OriginX, data.OriginZ, value))
        {
            return false;
        }

        const double cellSize = ResolveScatterCellSize(spacing);
        const double quantum = data.ChunkSizeMeters / 65535.0;
        // float32 の最近値への相対誤差は通常 2^-24 以下。非正規数では半刻みを元の間隔の下限で割る。
        constexpr double HalfStep = 0.5 * std::numeric_limits<float>::denorm_min();
        const double relativeError = specSpacing > 0.0 ? 0.0 :
            (spacing <= (std::numeric_limits<float>::min)() ? HalfStep / (spacing - HalfStep) : 0x1.0p-24);
        ScatterCellDetail::SearchAxis xRange, zRange;
        if (!ScatterCellDetail::ResolveSearchAxis(value.PositionX, data.OriginX, cellSize, quantum, relativeError, xRange) ||
            !ScatterCellDetail::ResolveSearchAxis(value.PositionZ, data.OriginZ, cellSize, quantum, relativeError, zRange))
        {
            return false;
        }

        const uint64_t speciesKey = ScatterSpeciesKey(species.Name);
        bool bFound = false;
        int64_t foundX = 0, foundZ = 0;
        for (int64_t row = zRange.First; row <= zRange.Last; ++row)
        {
            const int64_t z = zRange.CenterFirst(row);
            for (int64_t column = xRange.First; column <= xRange.Last; ++column)
            {
                const int64_t x = xRange.CenterFirst(column);
                const auto random = EvaluateScatterCellRandom(data.Seed, speciesKey, x, z);
                if (static_cast<uint8_t>(random.Rank >> 56) != value.Rank ||
                    std::abs(ScatterCellPosition(data.OriginX, x, random.JitterX, cellSize) - value.PositionX) > xRange.Tolerance ||
                    std::abs(ScatterCellPosition(data.OriginZ, z, random.JitterZ, cellSize) - value.PositionZ) > zRange.Tolerance)
                {
                    continue;
                }
                if (bFound)
                {
                    return false;
                }
                bFound = true;
                foundX = x;
                foundZ = z;
            }
        }
        if (!bFound)
        {
            return false;
        }
        outCellX = foundX;
        outCellZ = foundZ;
        return true;
    }
} // namespace NorvesLib::Core::Scatter
