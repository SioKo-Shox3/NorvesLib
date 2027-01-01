// 全体格子から地形の環境と各種マスクを求め、マスクにペイントを適用する。
#include "TerrainMasks.h"

#include "Container/PointerTypes.h"
#include "Thread/Thread.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

#include "stb_image.h"

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;

        constexpr uint32_t MaxBlurRadiusCells = 4096;
        constexpr size_t MaxSplatLayers = 8;
        constexpr size_t PuddlePaintGroup = 5;
        constexpr size_t SplatPaintGroup = 6;
        constexpr size_t PaintGroupCount = SplatPaintGroup + MaxSplatLayers;

        template <typename... Args>
        bool Fail(AnsiString& error, const char* format, Args... args)
        {
            char text[2048];
            std::snprintf(text, sizeof(text), format, args...);
            error = text;
            return false;
        }

        struct StbiPixels
        {
            stbi_uc* Data = nullptr;
            ~StbiPixels() { stbi_image_free(Data); }
        };

        struct FloodEntry
        {
            double Height;
            size_t Sequence;
            size_t Index;
        };

        bool FloodBefore(const FloodEntry& a, const FloodEntry& b)
        {
            return a.Height < b.Height || (a.Height == b.Height && a.Sequence < b.Sequence);
        }

        // 標準コンテナを持つ優先度付きキューは使わず、投入順を含む最小ヒープを作る。
        class FloodHeap
        {
        public:
            void Push(const FloodEntry& entry)
            {
                m_entries.push_back(entry);
                size_t index = m_entries.size() - 1;
                while (index > 0)
                {
                    const size_t parent = (index - 1) / 2;
                    if (!FloodBefore(m_entries[index], m_entries[parent]))
                    {
                        break;
                    }
                    std::swap(m_entries[index], m_entries[parent]);
                    index = parent;
                }
            }

            FloodEntry Pop()
            {
                const FloodEntry result = m_entries.front();
                m_entries.front() = m_entries.back();
                m_entries.pop_back();
                size_t index = 0;
                while (index < m_entries.size() / 2)
                {
                    const size_t left = index * 2 + 1;
                    const size_t right = left + 1;
                    size_t child = left;
                    if (right < m_entries.size() && FloodBefore(m_entries[right], m_entries[left]))
                    {
                        child = right;
                    }
                    if (!FloodBefore(m_entries[child], m_entries[index]))
                    {
                        break;
                    }
                    std::swap(m_entries[index], m_entries[child]);
                    index = child;
                }
                return result;
            }

            bool Empty() const { return m_entries.empty(); }

        private:
            VariableArray<FloodEntry> m_entries;
        };

        bool ValidateGridDimensions(const TerrainHeightGrid& grid, AnsiString& outError)
        {
            if (grid.Width < 2 || grid.Height < 2)
            {
                return Fail(outError, "高さ格子は %u×%u 標本です。幅・高さをそれぞれ 2 以上にしてください。", grid.Width, grid.Height);
            }
            const uint64_t count64 = static_cast<uint64_t>(grid.Width) * grid.Height;
            if (count64 > std::numeric_limits<size_t>::max() / 4 || grid.HeightsM.size() != count64)
            {
                return Fail(outError, "高さ格子 %u×%u の標本数は %zu 個か格納上限を超えています。格納可能な寸法と Width*Height 個の高さを指定してください。",
                            grid.Width, grid.Height, grid.HeightsM.size());
            }
            return true;
        }

        bool ValidateGridHeights(const TerrainHeightGrid& grid, AnsiString& outError)
        {
            for (size_t i = 0; i < grid.HeightsM.size(); ++i)
            {
                if (!std::isfinite(grid.HeightsM[i]))
                {
                    return Fail(outError, "高さ標本 (x=%zu, z=%zu) が非有限です。有限の高さ [m] に修正してください。", i % grid.Width, i / grid.Width);
                }
            }
            return true;
        }

        void ComputeFlowAccumulation(const TerrainHeightGrid& grid, VariableArray<double>& accumulation, VariableArray<double>& filled)
        {
            const size_t count = grid.HeightsM.size();
            filled.resize(count);
            constexpr size_t unvisited = std::numeric_limits<size_t>::max();
            constexpr size_t noReceiver = unvisited - 1;
            VariableArray<size_t> receiver(count, unvisited);
            VariableArray<size_t> order;
            order.reserve(count);
            FloodHeap heap;
            size_t sequence = 0;

            // 外周は z の昇順、同じ行では x の昇順で投入する。
            const auto addBoundary = [&](size_t index)
            {
                receiver[index] = noReceiver;
                filled[index] = grid.HeightsM[index];
                heap.Push({grid.HeightsM[index], sequence++, index});
            };
            for (uint32_t x = 0; x < grid.Width; ++x)
            {
                addBoundary(x);
            }
            for (uint32_t z = 1; z < grid.Height - 1; ++z)
            {
                addBoundary(static_cast<size_t>(z) * grid.Width);
                addBoundary(static_cast<size_t>(z) * grid.Width + grid.Width - 1);
            }
            const size_t lastRow = static_cast<size_t>(grid.Height - 1) * grid.Width;
            for (uint32_t x = 0; x < grid.Width; ++x)
            {
                addBoundary(lastRow + x);
            }

            while (!heap.Empty())
            {
                const FloodEntry current = heap.Pop();
                order.push_back(current.Index);
                const uint32_t x = static_cast<uint32_t>(current.Index % grid.Width);
                const uint32_t z = static_cast<uint32_t>(current.Index / grid.Width);
                const uint32_t minX = x == 0 ? x : x - 1;
                const uint32_t maxX = x == grid.Width - 1 ? x : x + 1;
                const uint32_t minZ = z == 0 ? z : z - 1;
                const uint32_t maxZ = z == grid.Height - 1 ? z : z + 1;
                // 8 近傍は z の昇順、同じ行では x の昇順で投入する。
                for (uint32_t nz = minZ; nz <= maxZ; ++nz)
                {
                    for (uint32_t nx = minX; nx <= maxX; ++nx)
                    {
                        const size_t neighbor = static_cast<size_t>(nz) * grid.Width + nx;
                        if (receiver[neighbor] != unvisited)
                        {
                            continue;
                        }
                        receiver[neighbor] = current.Index;
                        filled[neighbor] = std::max(grid.HeightsM[neighbor], current.Height);
                        heap.Push({filled[neighbor], sequence++, neighbor});
                    }
                }
            }

            accumulation.assign(count, 1.0);
            for (size_t i = order.size(); i > 0; --i)
            {
                const size_t index = order[i - 1];
                if (receiver[index] != noReceiver)
                {
                    accumulation[receiver[index]] += accumulation[index];
                }
            }
        }

        double Ramp(double value, double start, double end)
        {
            if (value <= start)
            {
                return 0.0;
            }
            if (value >= end)
            {
                return 1.0;
            }
            const double width = end - start;
            if (std::isfinite(width))
            {
                return (value - start) / width;
            }
            return (value * 0.5 - start * 0.5) / (end * 0.5 - start * 0.5);
        }

        double HeightGradient(double low, double high, uint32_t distance, double cellSizeM)
        {
            const double difference = high - low;
            const double spacing = distance * cellSizeM;
            if (std::isfinite(difference) && std::isfinite(spacing))
            {
                return difference / spacing;
            }
            return ((high * 0.5 - low * 0.5) / cellSizeM) * (2.0 / distance);
        }

        double HeightLaplacian(double left, double right, double top, double bottom, double height, double cellSizeM)
        {
            const double numerator = right + left + bottom + top - 4.0 * height;
            const double cellSquared = cellSizeM * cellSizeM;
            if (std::isfinite(numerator) && std::isfinite(cellSquared) && cellSquared > 0.0)
            {
                return numerator / cellSquared;
            }
            if (std::isfinite(numerator))
            {
                return (numerator / cellSizeM) / cellSizeM;
            }
            const double scaled = right * 0.125 + left * 0.125 + bottom * 0.125 + top * 0.125 - height * 0.5;
            return ((scaled / cellSizeM) / cellSizeM) * 8.0;
        }

        double Band(double value, const TerrainBandRule& rule)
        {
            if (!rule.bEnabled || (value >= rule.Min && value <= rule.Max))
            {
                return 1.0;
            }
            if (rule.Soft == 0.0)
            {
                return 0.0;
            }
            const double distance = value < rule.Min ? rule.Min - value : value - rule.Max;
            return std::max(0.0, 1.0 - distance / rule.Soft);
        }

        uint64_t SplitMix64(uint64_t value)
        {
            value += 0x9e3779b97f4a7c15ull;
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
            return value ^ (value >> 31);
        }

        double Hash01(uint64_t xHash, uint32_t z)
        {
            return static_cast<double>(SplitMix64(xHash ^ z) >> 11) * (1.0 / 9007199254740992.0);
        }

        double ValueNoise(uint64_t prefix, uint32_t x, uint32_t z, double latticeSpacing)
        {
            const double gx = static_cast<double>(x) / latticeSpacing;
            const double gz = static_cast<double>(z) / latticeSpacing;
            const double floorX = std::floor(gx);
            const double floorZ = std::floor(gz);
            // uint32 座標は 2^32 で折り返し、範囲外の実数からの整数変換を避ける。
            const uint32_t ix = static_cast<uint32_t>(floorX < 4294967296.0 ? floorX : std::fmod(floorX, 4294967296.0));
            const uint32_t iz = static_cast<uint32_t>(floorZ < 4294967296.0 ? floorZ : std::fmod(floorZ, 4294967296.0));
            const double fx = gx - floorX;
            const double fz = gz - floorZ;
            const double sx = fx * fx * (3.0 - 2.0 * fx);
            const double sz = fz * fz * (3.0 - 2.0 * fz);
            const uint64_t left = SplitMix64(prefix ^ ix);
            const uint64_t right = SplitMix64(prefix ^ (ix + 1u));
            const double top = std::lerp(Hash01(left, iz), Hash01(right, iz), sx);
            const double bottom = std::lerp(Hash01(left, iz + 1u), Hash01(right, iz + 1u), sx);
            return std::lerp(top, bottom, sz);
        }

        uint8_t Quantize(double value)
        {
            return static_cast<uint8_t>(std::round(std::clamp(value, 0.0, 1.0) * 255.0));
        }

        double ApplyPaints(double value, size_t sample, const VariableArray<size_t>& group,
                           const TerrainRecipe& recipe, Span<const TerrainPaintImage> paints)
        {
            for (size_t paintIndex : group)
            {
                const double p = static_cast<double>(paints[paintIndex].Values[sample]) / 255.0;
                const double alpha = static_cast<double>(paints[paintIndex].Alpha[sample]) / 255.0;
                if (recipe.Paints[paintIndex].Mode == TerrainPaintMode::Override)
                {
                    value = value * (1.0 - alpha) + p * alpha;
                }
                else
                {
                    value *= (1.0 - alpha) + p * alpha;
                }
            }
            return value;
        }

        bool ValidNoise(const TerrainNoiseRule& rule)
        {
            return std::isfinite(rule.Amplitude) && rule.Amplitude >= 0.0 &&
                   std::isfinite(rule.ScaleM) && rule.ScaleM > 0.0;
        }

        bool ValidBand(const TerrainBandRule& rule)
        {
            return std::isfinite(rule.Min) && std::isfinite(rule.Max) && std::isfinite(rule.Soft) &&
                   rule.Max >= rule.Min && rule.Soft >= 0.0;
        }

        bool ValidNoiseCoordinates(const TerrainNoiseRule& noise, double cellSizeM, uint32_t maxCoordinate)
        {
            if (noise.Amplitude == 0.0)
            {
                return true;
            }
            const double spacing = noise.ScaleM / cellSizeM;
            return spacing > 0.0 && std::isfinite(static_cast<double>(maxCoordinate) / spacing);
        }

        bool ValidBlurSigma(double sigmaM, double cellSizeM)
        {
            const double radius = std::ceil(3.0 * (sigmaM / cellSizeM));
            return std::isfinite(sigmaM) && sigmaM >= 0.0 && std::isfinite(radius) && radius <= MaxBlurRadiusCells;
        }

        bool ValidateRecipe(const TerrainRecipe& recipe, double cellSizeM, uint32_t maxCoordinate, AnsiString& error)
        {
            const TerrainPuddleRule& puddle = recipe.Puddle;
            if (!ValidBlurSigma(puddle.BlurSigmaM, cellSizeM))
            {
                return Fail(error, "recipe.puddle.blur_sigma_m が無効です。有限の 0 以上の値を指定し、ceil(3*blur_sigma_m/CellSizeM) を 4096 以下にしてください。");
            }
            if (!std::isfinite(puddle.BlurFullM) || puddle.BlurFullM <= 0.0 ||
                !std::isfinite(puddle.FillFullM) || puddle.FillFullM <= 0.0 ||
                !std::isfinite(puddle.FlowRefCells) || puddle.FlowRefCells <= 0.0)
            {
                return Fail(error, "recipe.puddle.blur_full_m、recipe.puddle.fill_full_m または recipe.puddle.flow_ref_cells が無効です。有限で正の値を指定してください。");
            }
            if (!std::isfinite(puddle.BlurWeight) || puddle.BlurWeight < 0.0 ||
                !std::isfinite(puddle.FillWeight) || puddle.FillWeight < 0.0 ||
                !std::isfinite(puddle.FlowWeight) || puddle.FlowWeight < 0.0)
            {
                return Fail(error, "recipe.puddle.blur_weight、recipe.puddle.fill_weight または recipe.puddle.flow_weight が無効です。有限で 0 以上の重みを指定してください。");
            }
            if (!std::isfinite(puddle.SlopeStartDeg) || !std::isfinite(puddle.SlopeZeroDeg) ||
                puddle.SlopeStartDeg > puddle.SlopeZeroDeg)
            {
                return Fail(error, "recipe.puddle.slope_start_deg または recipe.puddle.slope_zero_deg が無効です。有限の値を指定し、slope_start_deg を slope_zero_deg 以下にしてください。");
            }
            if (!ValidNoise(puddle.Noise) || !ValidNoiseCoordinates(puddle.Noise, cellSizeM, maxCoordinate))
            {
                return Fail(error, "recipe.puddle.noise.amplitude または recipe.puddle.noise.scale_m が無効です。有限の値、0 以上の amplitude、正の scale_m と計算可能な格子間隔を指定してください。");
            }
            const TerrainWetnessRule& wet = recipe.Wetness;
            if (!std::isfinite(wet.FlowWeight) ||
                !std::isfinite(wet.FlowRefCells) || wet.FlowRefCells <= 0.0 ||
                !std::isfinite(wet.LowWeight) ||
                !std::isfinite(wet.LowFullM) || !std::isfinite(wet.LowZeroM) || wet.LowZeroM <= wet.LowFullM ||
                !std::isfinite(wet.ConcaveWeight) ||
                !std::isfinite(wet.ConcaveFullPerM) || wet.ConcaveFullPerM <= 0.0)
            {
                return Fail(error, "wetness の値または範囲が無効です。有限の値を指定し、基準値を正、low_zero_m を low_full_m より大きくしてください。");
            }
            if (!std::isfinite(recipe.DryGrass.Base) || !ValidNoise(recipe.DryGrass.Noise) ||
                !ValidNoiseCoordinates(recipe.DryGrass.Noise, cellSizeM, maxCoordinate))
            {
                return Fail(error, "dry_grass の値または雑音の座標が無効です。有限の値、0 以上の amplitude、正の scale_m と計算可能な格子間隔を指定してください。");
            }
            const TerrainRockRule& rock = recipe.Rock;
            if (!std::isfinite(rock.SlopeStartDeg) || !std::isfinite(rock.SlopeFullDeg) || rock.SlopeFullDeg <= rock.SlopeStartDeg)
            {
                return Fail(error, "rock の傾斜範囲が無効です。有限の値を指定し、slope_full_deg を slope_start_deg より大きくしてください。");
            }
            const TerrainGrassDensityRule& grass = recipe.GrassDensity;
            if (!std::isfinite(grass.Base) || !std::isfinite(grass.SlopeStartDeg) || !std::isfinite(grass.SlopeZeroDeg) ||
                grass.SlopeZeroDeg <= grass.SlopeStartDeg || !std::isfinite(grass.WetStart) || !std::isfinite(grass.WetZero) ||
                grass.WetZero <= grass.WetStart || !std::isfinite(grass.RoadSuppress) || grass.RoadSuppress < 0.0 ||
                !std::isfinite(grass.RockSuppress) || grass.RockSuppress < 0.0)
            {
                return Fail(error, "grass_density の値または範囲が無効です。有限の値、増加する傾斜・湿り範囲、0 以上の抑制係数を指定してください。");
            }
            for (size_t k = 0; k < recipe.SplatLayers.size(); ++k)
            {
                const TerrainSplatLayerRule& layer = recipe.SplatLayers[k];
                if (!std::isfinite(layer.Weight) || layer.Weight < 0.0 || !ValidBand(layer.SlopeDeg) ||
                    !ValidBand(layer.HeightM) || !ValidBand(layer.Wetness) || !ValidNoise(layer.Noise) ||
                    !ValidNoiseCoordinates(layer.Noise, cellSizeM, maxCoordinate))
                {
                    return Fail(error, "splat の層 %zu の値、範囲または雑音の座標が無効です。有限の値、0 以上の重み・soft・amplitude、正の scale_m と計算可能な格子間隔を指定してください。", k);
                }
            }
            return true;
        }

        // 呼び出しごとに全帯の終了を待つため、次の段は前段の完成した配列だけを読む。
        template <typename BandFunction>
        void RunRowBands(uint32_t height, uint32_t threadCount, VariableArray<NorvesLib::Thread::Thread>& workers,
                         const BandFunction& function)
        {
            if (threadCount <= 1)
            {
                function(0, height);
                return;
            }
            workers.clear();
            try
            {
                for (uint32_t i = 0; i < threadCount; ++i)
                {
                    const uint32_t firstRow = static_cast<uint32_t>(static_cast<uint64_t>(height) * i / threadCount);
                    const uint32_t endRow = static_cast<uint32_t>(static_cast<uint64_t>(height) * (i + 1) / threadCount);
                    workers.emplace_back([firstRow, endRow, &function]()
                    {
                        function(firstRow, endRow);
                    });
                }
            }
            catch (...)
            {
                // 起動途中の失敗でも、参照した関数や作業配列の寿命内に全ワーカーを終える。
                for (NorvesLib::Thread::Thread& worker : workers)
                {
                    worker.Join();
                }
                throw;
            }
            for (NorvesLib::Thread::Thread& worker : workers)
            {
                worker.Join();
            }
        }

        // 点対称に折り返し、折り返し先も範囲外なら端の標本を参照する。
        double ExtendedHeight(const VariableArray<double>& heights, size_t origin, size_t stride, uint32_t length, int64_t coordinate)
        {
            const int64_t last = static_cast<int64_t>(length) - 1;
            if (coordinate < 0)
            {
                const size_t reflected = static_cast<size_t>(std::min(-coordinate, last));
                return 2.0 * heights[origin] - heights[origin + reflected * stride];
            }
            if (coordinate > last)
            {
                const size_t reflected = static_cast<size_t>(std::max(2 * last - coordinate, int64_t{0}));
                return 2.0 * heights[origin + static_cast<size_t>(last) * stride] - heights[origin + reflected * stride];
            }
            return heights[origin + static_cast<size_t>(coordinate) * stride];
        }

        struct TerrainBands
        {
            uint32_t ThreadCount;
            VariableArray<NorvesLib::Thread::Thread> Workers;
            VariableArray<size_t> Failures;
            const char* ErrorFormat;

            TerrainBands(uint32_t height, uint32_t threadCount, const char* errorFormat)
                : ThreadCount(threadCount), Failures(height, std::numeric_limits<size_t>::max()), ErrorFormat(errorFormat)
            {
                if (ThreadCount == 0)
                {
                    ThreadCount = std::max(1u, NorvesLib::Thread::Thread::GetHardwareConcurrency());
                }
                ThreadCount = std::min(ThreadCount, height);
                Workers.reserve(ThreadCount);
            }

            bool CheckRows(uint32_t width, AnsiString& error) const
            {
                // 各行は最初の失敗だけを記録する。行の昇順で走査すると最小の標本添字になる。
                for (size_t index : Failures)
                {
                    if (index != std::numeric_limits<size_t>::max())
                    {
                        return Fail(error, ErrorFormat, index % width, index / width);
                    }
                }
                return true;
            }
        };

        // 横、縦の順にガウスぼかしをかける。σ は標本間隔を単位とする。
        bool BlurHeights(const TerrainHeightGrid& grid, double sigma, TerrainBands& bands,
                         VariableArray<double>& blurred, AnsiString& error)
        {
            const int64_t radius = static_cast<int64_t>(std::ceil(3.0 * sigma));
            if (radius == 0)
            {
                blurred = grid.HeightsM;
                return true;
            }
            VariableArray<double> kernel(static_cast<size_t>(2 * radius + 1));
            VariableArray<double> blurX(grid.HeightsM.size());
            blurred.resize(grid.HeightsM.size());
            double sum = 0.0;
            for (int64_t k = -radius; k <= radius; ++k)
            {
                // σ が極小でも中心の重みは 1 とし、0/0 を避ける。
                const double distance = static_cast<double>(k) / sigma;
                const double weight = k == 0 ? 1.0 : std::exp(-0.5 * distance * distance);
                kernel[static_cast<size_t>(k + radius)] = weight;
                sum += weight;
            }
            for (double& weight : kernel)
            {
                weight /= sum;
            }
            const auto blurBand = [&](bool bAlongX, uint32_t firstRow, uint32_t endRow)
            {
                const VariableArray<double>& source = bAlongX ? grid.HeightsM : blurX;
                VariableArray<double>& target = bAlongX ? blurX : blurred;
                const uint32_t length = bAlongX ? grid.Width : grid.Height;
                const size_t stride = bAlongX ? 1 : grid.Width;
                for (uint32_t z = firstRow; z < endRow; ++z)
                {
                    for (uint32_t x = 0; x < grid.Width; ++x)
                    {
                        const size_t index = static_cast<size_t>(z) * grid.Width + x;
                        const size_t origin = bAlongX ? static_cast<size_t>(z) * grid.Width : x;
                        const int64_t coordinate = bAlongX ? x : z;
                        double value = 0.0;
                        // 標本ごとの加算順は帯の分割に依らず、常に -r から +r。
                        for (int64_t k = -radius; k <= radius; ++k)
                        {
                            value += kernel[static_cast<size_t>(k + radius)] *
                                ExtendedHeight(source, origin, stride, length, coordinate + k);
                        }
                        target[index] = value;
                        if (!std::isfinite(value))
                        {
                            bands.Failures[z] = index;
                            break;
                        }
                    }
                }
            };
            RunRowBands(grid.Height, bands.ThreadCount, bands.Workers, [&](uint32_t first, uint32_t end)
            {
                blurBand(true, first, end);
            });
            if (!bands.CheckRows(grid.Width, error))
            {
                return false;
            }
            RunRowBands(grid.Height, bands.ThreadCount, bands.Workers, [&](uint32_t first, uint32_t end)
            {
                blurBand(false, first, end);
            });
            return bands.CheckRows(grid.Width, error);
        }

        bool ComputePuddle(const TerrainHeightGrid& grid, double cellSizeM, uint64_t seedHash, const TerrainRecipe& recipe,
                           Span<const TerrainPaintImage> paints, const VariableArray<size_t>& paintGroup,
                           const VariableArray<double>& accumulation, const VariableArray<double>& filled, uint32_t threadCount,
                           VariableArray<uint8_t>& bytes, AnsiString& error)
        {
            const TerrainPuddleRule& rule = recipe.Puddle;
            TerrainBands bands(grid.Height, threadCount,
                "標本 (x=%zu, z=%zu) の凹み度の計算結果が非有限です。高さ・標本間隔・recipe.puddle の値を見直してください。");
            VariableArray<double> smooth;
            if (!BlurHeights(grid, rule.BlurSigmaM / cellSizeM, bands, smooth, error))
            {
                return false;
            }
            const double flowDenominator = std::log1p(rule.FlowRefCells);
            const double noiseSpacing = rule.Noise.ScaleM / cellSizeM;
            const uint64_t puddlePrefix = SplitMix64(seedHash ^ 2u);
            constexpr double radiansToDegrees = 57.2957795130823208768;
            RunRowBands(grid.Height, bands.ThreadCount, bands.Workers, [&](uint32_t firstRow, uint32_t endRow)
            {
                for (uint32_t z = firstRow; z < endRow; ++z)
                {
                    const uint32_t prevZ = z == 0 ? z : z - 1;
                    const uint32_t nextZ = z == grid.Height - 1 ? z : z + 1;
                    for (uint32_t x = 0; x < grid.Width; ++x)
                    {
                        const size_t index = static_cast<size_t>(z) * grid.Width + x;
                        const uint32_t prevX = x == 0 ? x : x - 1;
                        const uint32_t nextX = x == grid.Width - 1 ? x : x + 1;
                        const double h = grid.HeightsM[index];
                        const double blurDepth = (smooth[index] - h) / rule.BlurFullM;
                        const double fillDepth = (filled[index] - h) / rule.FillFullM;
                        const double b = std::clamp(blurDepth, 0.0, 1.0);
                        const double d = std::clamp(fillDepth, 0.0, 1.0);
                        const double q = std::clamp(std::log1p(accumulation[index]) / flowDenominator, 0.0, 1.0);
                        const double dhdx = HeightGradient(grid.HeightsM[static_cast<size_t>(z) * grid.Width + prevX],
                            grid.HeightsM[static_cast<size_t>(z) * grid.Width + nextX], nextX - prevX, cellSizeM);
                        const double dhdz = HeightGradient(grid.HeightsM[static_cast<size_t>(prevZ) * grid.Width + x],
                            grid.HeightsM[static_cast<size_t>(nextZ) * grid.Width + x], nextZ - prevZ, cellSizeM);
                        const double slope = std::atan(std::sqrt(dhdx * dhdx + dhdz * dhdz)) * radiansToDegrees;
                        const double gate = 1.0 - Ramp(slope, rule.SlopeStartDeg, rule.SlopeZeroDeg);
                        double noiseFactor = 1.0;
                        if (rule.Noise.Amplitude != 0.0)
                        {
                            noiseFactor = 1.0 + rule.Noise.Amplitude *
                                (2.0 * ValueNoise(puddlePrefix, x, z, noiseSpacing) - 1.0);
                        }
                        const double combined = (rule.BlurWeight * b + rule.FillWeight * d + rule.FlowWeight * q) *
                            gate * std::max(0.0, noiseFactor);
                        double p = std::clamp(combined, 0.0, 1.0);
                        p = ApplyPaints(p, index, paintGroup, recipe, paints);
                        if (!std::isfinite(blurDepth) || !std::isfinite(fillDepth) || !std::isfinite(q) ||
                            !std::isfinite(slope) || !std::isfinite(noiseFactor) || !std::isfinite(combined) || !std::isfinite(p))
                        {
                            bands.Failures[z] = index;
                            break;
                        }
                        bytes[index] = Quantize(p);
                    }
                }
            });
            return bands.CheckRows(grid.Width, error);
        }

        bool ValidateEnvironment(const TerrainHeightGrid& grid, double cellSizeM, const TerrainEnvironmentRule& rule,
                                 Span<const double> flow, AnsiString& error)
        {
            if (!ValidateGridDimensions(grid, error))
            {
                return false;
            }
            if (!std::isfinite(cellSizeM) || cellSizeM <= 0.0)
            {
                return Fail(error, "CellSizeM=%.17g は無効です。有限で正の標本間隔 [m] を指定してください。", cellSizeM);
            }
            if (flow.size() != grid.HeightsM.size() || !flow.data())
            {
                return Fail(error, "高さ格子は %zu 標本です。各標本に対応する流れの集積を 1 つずつ渡してください。", grid.HeightsM.size());
            }
            if (!std::isfinite(rule.LatitudeDeg) || std::abs(rule.LatitudeDeg) > 90.0 ||
                !std::isfinite(rule.NorthAzimuthOffsetDeg) || !std::isfinite(rule.WindYawDeg))
            {
                return Fail(error, "緯度は -90～90 度、北の方位と風が吹いていく方位は有限の角度で指定してください。");
            }
            if (!std::isfinite(rule.FlowRefCells) || rule.FlowRefCells <= 0.0 ||
                !std::isfinite(rule.SunRange) || rule.SunRange <= 0.0 ||
                !std::isfinite(rule.SunShadowSoftDeg) || rule.SunShadowSoftDeg < 0.0)
            {
                return Fail(error, "FlowRefCells と SunRange は正の有限値、SunShadowSoftDeg は 0 以上の有限値にしてください。");
            }
            if (!ValidBlurSigma(rule.WindBlurSigmaM, cellSizeM) || !ValidBlurSigma(rule.SoilBlurSigmaM, cellSizeM))
            {
                return Fail(error, "WindBlurSigmaM と SoilBlurSigmaM は 0 以上の有限値にし、ぼかしの半径（σ の 3 倍）を標本間隔の %u 倍以内にしてください。", MaxBlurRadiusCells);
            }
            if (!std::isfinite(rule.WindReliefFullM) || rule.WindReliefFullM <= 0.0 ||
                !std::isfinite(rule.WindSlopeFullDeg) || rule.WindSlopeFullDeg <= 0.0 || rule.WindSlopeFullDeg > 90.0 ||
                !std::isfinite(rule.WindReliefWeight) || rule.WindReliefWeight < 0.0 ||
                !std::isfinite(rule.WindSlopeWeight) || rule.WindSlopeWeight < 0.0)
            {
                return Fail(error, "風当たりの設定には有限値を使い、WindReliefFullM は正、WindSlopeFullDeg は 0 度より大きく 90 度以下、両方の重みは 0 以上にしてください。");
            }
            if (!std::isfinite(rule.SoilConcaveFullM) || rule.SoilConcaveFullM <= 0.0 ||
                !std::isfinite(rule.SoilSlopeStartDeg) || !std::isfinite(rule.SoilSlopeZeroDeg) ||
                rule.SoilSlopeStartDeg >= rule.SoilSlopeZeroDeg)
            {
                return Fail(error, "土の深さの設定には有限値を使い、SoilConcaveFullM は正、SoilSlopeZeroDeg は SoilSlopeStartDeg より大きくしてください。");
            }
            if (!ValidateGridHeights(grid, error))
            {
                return false;
            }
            for (size_t i = 0; i < flow.size(); ++i)
            {
                if (!std::isfinite(flow[i]) || flow[i] < 1.0 || flow[i] > static_cast<double>(flow.size()))
                {
                    return Fail(error, "標本 (x=%zu, z=%zu) の流入標本数が無効です。1～%zu の有限値を指定してください。",
                                i % grid.Width, i / grid.Width, flow.size());
                }
            }
            return true;
        }

        constexpr double RadiansToDegrees = 57.2957795130823208768;
        constexpr double DegreesToRadians = 1.0 / RadiansToDegrees;

        struct TerrainNormal
        {
            double X;
            double Y;
            double Z;
        };

        TerrainNormal SurfaceNormal(const TerrainHeightGrid& grid, uint32_t x, uint32_t z, double cellSizeM)
        {
            const uint32_t x0 = x == 0 ? x : x - 1;
            const uint32_t x1 = x == grid.Width - 1 ? x : x + 1;
            const uint32_t z0 = z == 0 ? z : z - 1;
            const uint32_t z1 = z == grid.Height - 1 ? z : z + 1;
            const size_t row = static_cast<size_t>(z) * grid.Width;
            const double dx = HeightGradient(grid.HeightsM[row + x0], grid.HeightsM[row + x1], x1 - x0, cellSizeM);
            const double dz = HeightGradient(grid.HeightsM[static_cast<size_t>(z0) * grid.Width + x],
                grid.HeightsM[static_cast<size_t>(z1) * grid.Width + x], z1 - z0, cellSizeM);
            const double length = std::hypot(dx, 1.0, dz);
            return {-dx / length, 1.0 / length, -dz / length};
        }

        struct TerrainHorizon
        {
            float ElevationDeg[8]{}; // +X から +Z に向かって 45 度ずつ。
        };

        // 線の両端から順に見て、今までに通った標本のうち、最も高い仰角で見えるものを求める。
        void ScanHorizonLine(const TerrainHeightGrid& grid, double cellSizeM, size_t start, size_t stride,
                             uint32_t length, uint32_t direction, uint32_t* hull, VariableArray<TerrainHorizon>& horizons)
        {
            const double step = direction % 2 == 0 ? 1.0 : std::sqrt(2.0);
            for (uint32_t pass = 0; pass < 2; ++pass)
            {
                const uint32_t facing = pass == 0 ? direction + 4 : direction;
                const auto indexAt = [&](uint32_t position)
                {
                    return start + stride * (pass == 0 ? position : length - 1 - position);
                };
                uint32_t size = 0;
                for (uint32_t i = 0; i < length; ++i)
                {
                    const size_t index = indexAt(i);
                    const auto slopeTo = [&](uint32_t j)
                    {
                        return HeightGradient(grid.HeightsM[index], grid.HeightsM[indexAt(j)], i - j, cellSizeM);
                    };
                    // さらに遠い点の方が高く見えるなら、手前の点はこの先も地平線にならない。
                    // 上側の凸包に各点を一度だけ積み、取り除くのも最大一度で済む。
                    double slope = size == 0 ? 0.0 : slopeTo(hull[size - 1]);
                    while (size >= 2)
                    {
                        const double farther = slopeTo(hull[size - 2]);
                        if (slope > farther)
                        {
                            break;
                        }
                        --size;
                        slope = farther;
                    }
                    const double elevation = std::atan(std::max(0.0, slope) / step);
                    horizons[index].ElevationDeg[facing] = static_cast<float>(elevation * RadiansToDegrees);
                    hull[size++] = i;
                }
            }
        }

        void ComputeHorizons(const TerrainHeightGrid& grid, double cellSizeM, TerrainBands& bands,
                             VariableArray<TerrainHorizon>& horizons)
        {
            const size_t width = grid.Width;
            const size_t height = grid.Height;
            const uint32_t count = std::min(bands.ThreadCount, grid.Width);
            const size_t longest = std::max(width, height);
            VariableArray<uint32_t> scratch(longest * count);
            RunRowBands(count, count, bands.Workers, [&](uint32_t worker, uint32_t)
            {
                uint32_t* hull = scratch.data() + longest * worker;
                for (size_t z = worker; z < height; z += count)
                {
                    ScanHorizonLine(grid, cellSizeM, z * width, 1, grid.Width, 0, hull, horizons);
                }
                for (size_t x = worker; x < width; x += count)
                {
                    ScanHorizonLine(grid, cellSizeM, x, width, grid.Height, 2, hull, horizons);
                }
                // 右上から上辺、左辺の順に始点をたどる。左右を反転するともう一方の対角線になる。
                for (size_t line = worker; line < width + height - 1; line += count)
                {
                    const size_t x = line < width ? width - 1 - line : 0;
                    const size_t z = line < width ? 0 : line - (width - 1);
                    const uint32_t length = static_cast<uint32_t>(std::min(width - x, height - z));
                    ScanHorizonLine(grid, cellSizeM, z * width + x, width + 1, length, 1, hull, horizons);
                    ScanHorizonLine(grid, cellSizeM, z * width + width - 1 - x, width - 1, length, 3, hull, horizons);
                }
            });
        }

        struct SunSample
        {
            double X;
            double Y;
            double Z;
            double AltitudeDeg;
            double WeightHours;
            uint32_t Sector;
            double Fraction;
        };

        VariableArray<SunSample> SampleSunPath(const TerrainEnvironmentRule& rule)
        {
            const float latitude = static_cast<float>(rule.LatitudeDeg);
            const float north = static_cast<float>(std::fmod(rule.NorthAzimuthOffsetDeg, 360.0));
            constexpr float days[] = {80, 172, 266, 355};
            VariableArray<SunSample> samples;
            samples.reserve(32);
            for (float day : days)
            {
                const auto sunAt = [&](double hours)
                {
                    return Core::Environment::ComputeSunAltAz(static_cast<float>(hours), day, latitude, north);
                };
                // 高度の正弦を A + B cos(時角) と置き、正午と真夜中の値から昼の長さを求める。
                const double noon = std::sin(sunAt(12).AltitudeDegrees * DegreesToRadians);
                const double midnight = std::sin(sunAt(0).AltitudeDegrees * DegreesToRadians);
                const double a = (noon + midnight) * 0.5;
                const double b = (noon - midnight) * 0.5;
                const double daylight = std::abs(b) < 1e-12 ? (a > 0.0 ? 24.0 : 0.0) :
                    2.0 * std::acos(std::clamp(-a / b, -1.0, 1.0)) * RadiansToDegrees / 15.0;
                if (daylight == 0.0)
                {
                    continue;
                }
                const double interval = daylight / 8.0;
                for (uint32_t i = 0; i < 8; ++i)
                {
                    const auto sun = sunAt(12.0 - daylight * 0.5 + (i + 0.5) * interval);
                    const double altitude = sun.AltitudeDegrees * DegreesToRadians;
                    const double azimuth = sun.AzimuthDegrees * DegreesToRadians;
                    const double sector = sun.AzimuthDegrees / 45.0;
                    const uint32_t lower = static_cast<uint32_t>(sector);
                    samples.push_back({std::cos(altitude) * std::cos(azimuth), std::sin(altitude),
                        std::cos(altitude) * std::sin(azimuth), sun.AltitudeDegrees, interval, lower, sector - lower});
                }
            }
            return samples;
        }

        double Irradiance(const TerrainNormal& normal, const TerrainHorizon& horizon,
                          Span<const SunSample> samples, double softDeg)
        {
            double sum = 0.0;
            for (const SunSample& sun : samples)
            {
                const double elevation = std::lerp(static_cast<double>(horizon.ElevationDeg[sun.Sector]),
                    static_cast<double>(horizon.ElevationDeg[(sun.Sector + 1) % 8]), sun.Fraction);
                const double delta = sun.AltitudeDeg - elevation;
                const double visible = softDeg == 0.0 ? (delta > 0.0 ? 1.0 : 0.0) : Ramp(delta, -softDeg, softDeg);
                const double dot = normal.X * sun.X + normal.Y * sun.Y + normal.Z * sun.Z;
                sum += sun.WeightHours * visible * std::max(0.0, dot);
            }
            return sum;
        }

        bool ComputeSunExposure(const TerrainHeightGrid& grid, double cellSizeM, const TerrainEnvironmentRule& rule,
                                TerrainBands& bands, VariableArray<double>& exposure, AnsiString& error)
        {
            const auto samples = SampleSunPath(rule);
            // 平地の基準にも同じ影のぼかしと加算順を使い、平地で日射比がちょうど 1 になるようにする。
            const double flat = Irradiance({0.0, 1.0, 0.0}, {}, samples, rule.SunShadowSoftDeg);
            if (!std::isfinite(flat) || flat <= 0.0)
            {
                return Fail(error, "平地の日射を求められません。緯度と影をぼかす角度を確認してください。");
            }
            VariableArray<TerrainHorizon> horizons(grid.HeightsM.size());
            ComputeHorizons(grid, cellSizeM, bands, horizons);
            exposure.resize(grid.HeightsM.size());
            RunRowBands(grid.Height, bands.ThreadCount, bands.Workers, [&](uint32_t first, uint32_t end)
            {
                for (uint32_t z = first; z < end; ++z)
                {
                    for (uint32_t x = 0; x < grid.Width; ++x)
                    {
                        const size_t index = static_cast<size_t>(z) * grid.Width + x;
                        const TerrainNormal normal = SurfaceNormal(grid, x, z, cellSizeM);
                        const double light = Irradiance(normal, horizons[index], samples, rule.SunShadowSoftDeg);
                        exposure[index] = std::clamp(0.5 + 0.5 * (light / flat - 1.0) / rule.SunRange, 0.0, 1.0);
                        if (normal.Y == 0.0 || !std::isfinite(exposure[index]))
                        {
                            bands.Failures[z] = index;
                            break;
                        }
                    }
                }
            });
            return bands.CheckRows(grid.Width, error);
        }

        void QuantizeSplat(const double* raw, size_t layerCount, uint8_t* bytes)
        {
            double sum = 0.0;
            double maxRaw = 0.0;
            for (size_t k = 0; k < layerCount; ++k)
            {
                sum += raw[k];
                maxRaw = std::max(maxRaw, raw[k]);
            }
            if (sum <= 0.0)
            {
                bytes[0] = 255;
                return;
            }
            // 有限の各層の和だけがあふれる場合も、比率を保って正規化する。
            const bool bScale = !std::isfinite(sum);
            if (bScale)
            {
                sum = 0.0;
                for (size_t k = 0; k < layerCount; ++k)
                {
                    sum += raw[k] / maxRaw;
                }
            }
            double remainder[MaxSplatLayers]{};
            unsigned used = 0;
            for (size_t k = 0; k < layerCount; ++k)
            {
                const double weight = (bScale ? raw[k] / maxRaw : raw[k]) / sum;
                const double scaled = weight * 255.0;
                const double integral = std::floor(scaled);
                bytes[k] = static_cast<uint8_t>(integral);
                used += bytes[k];
                remainder[k] = scaled - integral;
            }
            for (unsigned left = 255 - used; left > 0; --left)
            {
                size_t best = 0;
                for (size_t k = 1; k < layerCount; ++k)
                {
                    if (remainder[k] > remainder[best])
                    {
                        best = k;
                    }
                }
                ++bytes[best];
                remainder[best] = -1.0;
            }
        }
    } // namespace

    bool DecodeTerrainPaintPng(Span<const uint8_t> pngBytes, bool flipZ, TerrainPaintImage& out, AnsiString& outError)
    {
        outError.clear();
        try
        {
            constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
            if (pngBytes.size() < sizeof(signature) || std::memcmp(pngBytes.data(), signature, sizeof(signature)) != 0)
            {
                return Fail(outError, "ペイント画像に PNG 識別子がありません。8bit PNG ファイルを指定してください。");
            }
            if (pngBytes.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                return Fail(outError, "ペイント PNG が %zu バイトで読み込み上限を超えます。画像を小さくしてください。", pngBytes.size());
            }
            const int size = static_cast<int>(pngBytes.size());
            if (stbi_is_16_bit_from_memory(pngBytes.data(), size))
            {
                return Fail(outError, "ペイント PNG は 16bit です。8bit PNG に変換してください。");
            }
            int width = 0;
            int height = 0;
            int channels = 0;
            if (!stbi_info_from_memory(pngBytes.data(), size, &width, &height, &channels) || pngBytes.size() <= 24)
            {
                return Fail(outError, "ペイント PNG の情報を読めません。破損していない 8bit PNG を指定してください。");
            }
            if (pngBytes[24] != 8)
            {
                return Fail(outError, "ペイント PNG のビット深度は %u です。8bit PNG に変換してください。", unsigned(pngBytes[24]));
            }
            if (width < 1 || height < 1 || channels < 1 || channels > 4)
            {
                return Fail(outError, "ペイント PNG は %d×%d 標本、%d チャンネルです。正の寸法と 1..4 チャンネルの画像を指定してください。", width, height, channels);
            }
            const uint64_t count64 = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
            if (count64 > std::numeric_limits<size_t>::max())
            {
                return Fail(outError, "ペイント PNG の寸法 %d×%d が格納上限を超えます。画像を小さくしてください。", width, height);
            }
            StbiPixels pixels;
            pixels.Data = stbi_load_from_memory(pngBytes.data(), size, &width, &height, &channels, 0);
            if (!pixels.Data)
            {
                return Fail(outError, "ペイント PNG を復号できません。破損していない 8bit PNG を指定してください。");
            }
            TerrainPaintImage result;
            result.Width = static_cast<uint32_t>(width);
            result.Height = static_cast<uint32_t>(height);
            result.Values.resize(static_cast<size_t>(count64));
            result.Alpha.resize(static_cast<size_t>(count64));
            const int alphaChannel = channels == 2 ? 1 : (channels == 4 ? 3 : -1);
            for (uint32_t z = 0; z < result.Height; ++z)
            {
                const uint32_t sourceZ = flipZ ? result.Height - 1 - z : z;
                for (uint32_t x = 0; x < result.Width; ++x)
                {
                    const size_t target = static_cast<size_t>(z) * result.Width + x;
                    const size_t source = (static_cast<size_t>(sourceZ) * result.Width + x) * static_cast<size_t>(channels);
                    result.Values[target] = pixels.Data[source];
                    result.Alpha[target] = alphaChannel < 0 ? 255 : pixels.Data[source + static_cast<size_t>(alphaChannel)];
                }
            }
            out = std::move(result);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return Fail(outError, "ペイント PNG の展開用メモリを確保できません。画像の寸法を小さくしてください。");
        }
        catch (const std::length_error&)
        {
            return Fail(outError, "ペイント PNG の展開配列が格納上限を超えました。画像の寸法を小さくしてください。");
        }
    }

    bool ComputeTerrainFlow(const TerrainHeightGrid& grid, VariableArray<double>& outAccumulation,
                            VariableArray<double>& outFilledHeightsM, AnsiString& outError)
    {
        outError.clear();
        try
        {
            if (ValidateGridDimensions(grid, outError) && ValidateGridHeights(grid, outError))
            {
                ComputeFlowAccumulation(grid, outAccumulation, outFilledHeightsM);
                return true;
            }
        }
        catch (const std::bad_alloc&)
        {
            Fail(outError, "地形の流れ %u×%u の計算用メモリを確保できません。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
        catch (const std::length_error&)
        {
            Fail(outError, "地形の流れ %u×%u の計算用配列が格納上限を超えました。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
        outAccumulation.clear();
        outFilledHeightsM.clear();
        return false;
    }

    bool ComputeTerrainEnvironment(const TerrainHeightGrid& grid, double cellSizeM, const TerrainEnvironmentRule& rule,
                                   Span<const double> flowAccumulation, TerrainEnvironmentFields& outFields,
                                   AnsiString& outError, uint32_t threadCount)
    {
        outError.clear();
        try
        {
            if (!ValidateEnvironment(grid, cellSizeM, rule, flowAccumulation, outError))
            {
                return false;
            }
            TerrainBands bands(grid.Height, threadCount,
                "標本 (x=%zu, z=%zu) の環境を有限値で計算できません。高さ・標本間隔・環境の設定を見直してください。");
            TerrainEnvironmentFields result;
            if (!ComputeSunExposure(grid, cellSizeM, rule, bands, result.SunExposure, outError))
            {
                return false;
            }

            // 風と土の出力配列にいったん周囲の高さを入れる。平地は丸め誤差で高低差が生じないよう元の高さを使う。
            const bool bFlat = std::all_of(grid.HeightsM.begin(), grid.HeightsM.end(), [&](double h)
            {
                return h == grid.HeightsM.front();
            });
            if (!BlurHeights(grid, bFlat ? 0.0 : rule.WindBlurSigmaM / cellSizeM, bands, result.WindExposure, outError) ||
                !BlurHeights(grid, bFlat ? 0.0 : rule.SoilBlurSigmaM / cellSizeM, bands, result.SoilDepth, outError))
            {
                return false;
            }
            const double flowDenominator = std::log1p(rule.FlowRefCells);
            const double yaw = std::fmod(rule.WindYawDeg, 360.0) * DegreesToRadians;
            const double windX = std::cos(yaw);
            const double windZ = std::sin(yaw);
            const double slopeFull = std::sin(rule.WindSlopeFullDeg * DegreesToRadians);
            if (slopeFull <= 0.0)
            {
                return Fail(outError, "WindSlopeFullDeg が小さすぎて風当たりを計算できません。値を大きくしてください。");
            }
            result.Rgba.resize(grid.HeightsM.size() * 4);
            RunRowBands(grid.Height, bands.ThreadCount, bands.Workers, [&](uint32_t first, uint32_t end)
            {
                for (uint32_t z = first; z < end; ++z)
                {
                    for (uint32_t x = 0; x < grid.Width; ++x)
                    {
                        const size_t index = static_cast<size_t>(z) * grid.Width + x;
                        const double height = grid.HeightsM[index];
                        const TerrainNormal normal = SurfaceNormal(grid, x, z, cellSizeM);
                        const double flow = std::clamp(std::log1p(flowAccumulation[index]) / flowDenominator, 0.0, 1.0);
                        const double relief = std::clamp((height - result.WindExposure[index]) / rule.WindReliefFullM, -1.0, 1.0);
                        const double facing = std::clamp(-(normal.X * windX + normal.Z * windZ) / slopeFull, -1.0, 1.0);
                        const double wind = rule.WindReliefWeight * relief + rule.WindSlopeWeight * facing;
                        const double slope = std::atan2(std::hypot(normal.X, normal.Z), normal.Y) * RadiansToDegrees;
                        const double concave = std::clamp((result.SoilDepth[index] - height) / rule.SoilConcaveFullM, -1.0, 1.0);
                        const double soil = (1.0 - Ramp(slope, rule.SoilSlopeStartDeg, rule.SoilSlopeZeroDeg)) *
                            std::clamp(0.5 + 0.5 * concave, 0.0, 1.0);
                        if (!std::isfinite(flow) || !std::isfinite(wind) || !std::isfinite(soil))
                        {
                            bands.Failures[z] = index;
                            break;
                        }
                        result.WindExposure[index] = std::clamp(0.5 + 0.5 * wind, 0.0, 1.0);
                        result.SoilDepth[index] = soil;
                        result.Rgba[index * 4] = Quantize(flow);
                        result.Rgba[index * 4 + 1] = Quantize(result.SunExposure[index]);
                        result.Rgba[index * 4 + 2] = Quantize(result.WindExposure[index]);
                        result.Rgba[index * 4 + 3] = Quantize(soil);
                    }
                }
            });
            if (!bands.CheckRows(grid.Width, outError))
            {
                return false;
            }
            outFields = std::move(result);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return Fail(outError, "地形の環境 %u×%u の計算用メモリを確保できません。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
        catch (const std::length_error&)
        {
            return Fail(outError, "地形の環境 %u×%u の計算用配列が格納上限を超えました。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
    }

    bool ComputeTerrainMasks(const TerrainHeightGrid& grid, double cellSizeM, uint32_t seed, const TerrainRecipe& recipe,
                             Span<const TerrainPaintImage> paints, TerrainMaskFields& outFields, AnsiString& outError, uint32_t threadCount,
                             TerrainMaskIntermediates* outIntermediates)
    {
        outError.clear();
        try
        {
            if (!ValidateGridDimensions(grid, outError))
            {
                return false;
            }
            if (!std::isfinite(cellSizeM) || cellSizeM <= 0.0)
            {
                return Fail(outError, "CellSizeM=%.17g は無効です。有限で正の標本間隔 [m] を指定してください。", cellSizeM);
            }
            if (recipe.SplatLayers.size() > MaxSplatLayers)
            {
                return Fail(outError, "splat は %zu 層です。層数を 0..8 にしてください。", recipe.SplatLayers.size());
            }
            if (paints.size() != recipe.Paints.size())
            {
                return Fail(outError, "ペイント画像は %zu 個、recipe の指定は %zu 個です。同じ順序で同じ数の画像を渡してください。", paints.size(), recipe.Paints.size());
            }
            const size_t count = grid.HeightsM.size();
            if (!ValidateGridHeights(grid, outError))
            {
                return false;
            }
            if (!ValidateRecipe(recipe, cellSizeM, std::max(grid.Width, grid.Height) - 1, outError))
            {
                return false;
            }
            VariableArray<size_t> paintGroups[PaintGroupCount];
            for (size_t i = 0; i < paints.size(); ++i)
            {
                const TerrainPaintImage& image = paints[i];
                const TerrainPaintRule& rule = recipe.Paints[i];
                if (image.Width != grid.Width || image.Height != grid.Height || image.Values.size() != count || image.Alpha.size() != count)
                {
                    return Fail(outError, "ペイント %zu は %u×%u 標本、値 %zu 個・アルファ %zu 個です。高さ格子 %u×%u と同寸法の画像を指定してください。",
                                i, image.Width, image.Height, image.Values.size(), image.Alpha.size(), grid.Width, grid.Height);
                }
                if (rule.Mode != TerrainPaintMode::Override && rule.Mode != TerrainPaintMode::Multiply)
                {
                    return Fail(outError, "ペイント %zu の mode が無効です。override または multiply を指定してください。", i);
                }
                size_t group = 0;
                switch (rule.Target)
                {
                case TerrainPaintTarget::Wetness: group = 0; break;
                case TerrainPaintTarget::DryGrass: group = 1; break;
                case TerrainPaintTarget::Road: group = 2; break;
                case TerrainPaintTarget::Rock: group = 3; break;
                case TerrainPaintTarget::GrassDensity: group = 4; break;
                case TerrainPaintTarget::Puddle: group = PuddlePaintGroup; break;
                case TerrainPaintTarget::Splat:
                    if (rule.SplatLayerIndex >= recipe.SplatLayers.size())
                    {
                        return Fail(outError, "ペイント %zu の splat 層 %u は層数 %zu の範囲外です。存在する層を指定してください。",
                                    i, rule.SplatLayerIndex, recipe.SplatLayers.size());
                    }
                    group = SplatPaintGroup + rule.SplatLayerIndex;
                    break;
                default:
                    return Fail(outError, "ペイント %zu の target が無効です。対応するマスクまたは splat の層を指定してください。", i);
                }
                paintGroups[group].push_back(i);
            }

            VariableArray<double> accumulation;
            VariableArray<double> filled;
            ComputeFlowAccumulation(grid, accumulation, filled);
            TerrainMaskFields result;
            result.Width = grid.Width;
            result.Height = grid.Height;
            result.MaskRgba.resize(count * 4);
            result.GrassR8.resize(count);
            result.PuddleR8.resize(count);
            const size_t layerCount = recipe.SplatLayers.size();
            if (layerCount > 0)
            {
                result.Splat0Rgba.resize(count * 4);
            }
            if (layerCount > 4)
            {
                result.Splat1Rgba.resize(count * 4);
            }
            result.SplatLayerNames.reserve(layerCount);
            for (const TerrainSplatLayerRule& layer : recipe.SplatLayers)
            {
                result.SplatLayerNames.push_back(layer.Name);
            }
            Core::Container::TUniquePtr<TerrainMaskIntermediates> intermediates;
            if (outIntermediates)
            {
                intermediates = Core::Container::MakeUnique<TerrainMaskIntermediates>();
                intermediates->Wetness.resize(count);
                intermediates->DryGrass.resize(count);
                intermediates->Road.resize(count);
                intermediates->Rock.resize(count);
                intermediates->GrassDensity.resize(count);
            }
            const double flowDenominator = std::log1p(recipe.Wetness.FlowRefCells);
            const double drySpacing = recipe.DryGrass.Noise.ScaleM / cellSizeM;
            const uint64_t seedHash = SplitMix64(seed);
            const uint64_t dryPrefix = SplitMix64(seedHash ^ 1u);
            double splatSpacing[MaxSplatLayers]{};
            uint64_t splatPrefix[MaxSplatLayers]{};
            for (size_t k = 0; k < layerCount; ++k)
            {
                splatSpacing[k] = recipe.SplatLayers[k].Noise.ScaleM / cellSizeM;
                splatPrefix[k] = SplitMix64(seedHash ^ static_cast<uint32_t>(16 + k));
            }
            constexpr double radiansToDegrees = 57.2957795130823208768;
            for (uint32_t z = 0; z < grid.Height; ++z)
            {
                const uint32_t prevZ = z == 0 ? z : z - 1;
                const uint32_t nextZ = z == grid.Height - 1 ? z : z + 1;
                for (uint32_t x = 0; x < grid.Width; ++x)
                {
                    const uint32_t prevX = x == 0 ? x : x - 1;
                    const uint32_t nextX = x == grid.Width - 1 ? x : x + 1;
                    const size_t index = static_cast<size_t>(z) * grid.Width + x;
                    const double h = grid.HeightsM[index];
                    const double left = grid.HeightsM[static_cast<size_t>(z) * grid.Width + prevX];
                    const double right = grid.HeightsM[static_cast<size_t>(z) * grid.Width + nextX];
                    const double top = grid.HeightsM[static_cast<size_t>(prevZ) * grid.Width + x];
                    const double bottom = grid.HeightsM[static_cast<size_t>(nextZ) * grid.Width + x];
                    const double dhdx = HeightGradient(left, right, nextX - prevX, cellSizeM);
                    const double dhdz = HeightGradient(top, bottom, nextZ - prevZ, cellSizeM);
                    const double slope = std::atan(std::sqrt(dhdx * dhdx + dhdz * dhdz)) * radiansToDegrees;
                    const double flow = std::clamp(std::log1p(accumulation[index]) / flowDenominator, 0.0, 1.0);
                    const double low = 1.0 - Ramp(h, recipe.Wetness.LowFullM, recipe.Wetness.LowZeroM);
                    const double lap = HeightLaplacian(left, right, top, bottom, h, cellSizeM);
                    const double concave = std::clamp(lap / recipe.Wetness.ConcaveFullPerM, 0.0, 1.0);
                    double wet = std::clamp(recipe.Wetness.FlowWeight * flow + recipe.Wetness.LowWeight * low +
                                            recipe.Wetness.ConcaveWeight * concave, 0.0, 1.0);
                    double dry = recipe.DryGrass.Base;
                    if (recipe.DryGrass.Noise.Amplitude != 0.0)
                    {
                        dry += recipe.DryGrass.Noise.Amplitude * (2.0 * ValueNoise(dryPrefix, x, z, drySpacing) - 1.0);
                    }
                    dry = std::clamp(dry, 0.0, 1.0);
                    double road = 0.0;
                    double rock = Ramp(slope, recipe.Rock.SlopeStartDeg, recipe.Rock.SlopeFullDeg);
                    wet = ApplyPaints(wet, index, paintGroups[0], recipe, paints);
                    dry = ApplyPaints(dry, index, paintGroups[1], recipe, paints);
                    road = ApplyPaints(road, index, paintGroups[2], recipe, paints);
                    rock = ApplyPaints(rock, index, paintGroups[3], recipe, paints);
                    if (!std::isfinite(slope) || !std::isfinite(wet) || !std::isfinite(dry) || !std::isfinite(road) || !std::isfinite(rock))
                    {
                        return Fail(outError, "標本 (x=%u, z=%u) のマスクを有限値で計算できません。高さ・標本間隔・recipe の値の範囲を見直してください。", x, z);
                    }
                    if (intermediates)
                    {
                        intermediates->Wetness[index] = wet;
                        intermediates->DryGrass[index] = dry;
                        intermediates->Road[index] = road;
                        intermediates->Rock[index] = rock;
                    }
                    result.MaskRgba[index * 4] = Quantize(wet);
                    result.MaskRgba[index * 4 + 1] = Quantize(dry);
                    result.MaskRgba[index * 4 + 2] = Quantize(road);
                    result.MaskRgba[index * 4 + 3] = Quantize(rock);

                    if (layerCount > 0)
                    {
                        double raw[MaxSplatLayers]{};
                        for (size_t k = 0; k < layerCount; ++k)
                        {
                            const TerrainSplatLayerRule& layer = recipe.SplatLayers[k];
                            double noiseFactor = 1.0;
                            if (layer.Noise.Amplitude != 0.0)
                            {
                                noiseFactor = std::max(0.0, 1.0 + layer.Noise.Amplitude *
                                    (2.0 * ValueNoise(splatPrefix[k], x, z, splatSpacing[k]) - 1.0));
                            }
                            raw[k] = layer.Weight * Band(slope, layer.SlopeDeg) * Band(h, layer.HeightM) * Band(wet, layer.Wetness) * noiseFactor;
                            raw[k] = ApplyPaints(raw[k], index, paintGroups[SplatPaintGroup + k], recipe, paints);
                            if (!std::isfinite(raw[k]))
                            {
                                return Fail(outError, "標本 (x=%u, z=%u) の splat 層 %zu を有限値で計算できません。層の重み・雑音・ペイントの値を見直してください。", x, z, k);
                            }
                        }
                        uint8_t quantized[MaxSplatLayers]{};
                        QuantizeSplat(raw, layerCount, quantized);
                        for (size_t k = 0; k < 4; ++k)
                        {
                            result.Splat0Rgba[index * 4 + k] = quantized[k];
                        }
                        if (layerCount > 4)
                        {
                            for (size_t k = 0; k < 4; ++k)
                            {
                                result.Splat1Rgba[index * 4 + k] = quantized[k + 4];
                            }
                        }
                    }

                    const TerrainGrassDensityRule& rule = recipe.GrassDensity;
                    const double suppressed = rule.Base * (1.0 - Ramp(slope, rule.SlopeStartDeg, rule.SlopeZeroDeg)) *
                        (1.0 - Ramp(wet, rule.WetStart, rule.WetZero)) * (1.0 - rule.RoadSuppress * road) *
                        (1.0 - rule.RockSuppress * rock);
                    // GRS0 はペイントの前に 1 で切る。草の場では適性を掛けるまで上限を設けない。
                    const double grass = ApplyPaints(std::clamp(suppressed, 0.0, 1.0), index, paintGroups[4], recipe, paints);
                    if (intermediates)
                    {
                        intermediates->GrassDensity[index] = ApplyPaints(std::max(suppressed, 0.0), index, paintGroups[4], recipe, paints);
                    }
                    if (!std::isfinite(grass))
                    {
                        return Fail(outError, "標本 (x=%u, z=%u) の草密度を有限値で計算できません。grass_density とペイントの値を見直してください。", x, z);
                    }
                    result.GrassR8[index] = Quantize(grass);
                }
            }
            if (!ComputePuddle(grid, cellSizeM, seedHash, recipe, paints, paintGroups[PuddlePaintGroup],
                               accumulation, filled, threadCount, result.PuddleR8, outError))
            {
                return false;
            }
            if (intermediates)
            {
                intermediates->FlowAccumulation = std::move(accumulation);
                intermediates->FilledHeightsM = std::move(filled);
                *outIntermediates = std::move(*intermediates);
            }
            outFields = std::move(result);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return Fail(outError, "地形マスク %u×%u の計算用メモリを確保できません。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
        catch (const std::length_error&)
        {
            return Fail(outError, "地形マスク %u×%u の計算用配列が格納上限を超えました。入力寸法を小さくしてください。", grid.Width, grid.Height);
        }
    }
} // namespace NorvesLib::Tools::AssetCook
