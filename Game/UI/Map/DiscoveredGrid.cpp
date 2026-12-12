// 発見範囲をセル中心で判定し、行ごとのビット列と保存用ランを相互変換する。
#include "DiscoveredGrid.h"

#include "Core/Public/Text/JsonDocument.h"
#include "Core/Public/Text/JsonWriter.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <new>

namespace Game::UI::Map
{
    using NorvesLib::Core::JsonDocument;
    using NorvesLib::Core::JsonValue;
    using NorvesLib::Core::JsonWriter;

    namespace
    {
        constexpr uint32_t BitsPerWord = 64;

        bool Fail(Container::String* outError, const char* message)
        {
            if (outError)
            {
                *outError = message;
            }
            return false;
        }

        struct CellRange
        {
            uint32_t Begin;
            uint32_t End;
        };

        CellRange CandidateRange(const Scene::MapTransform& transform, Scene::MapAxis axis,
                                 double centerUV, double radiusMeters, uint32_t count)
        {
            const bool alongX = axis == Scene::MapAxis::PositiveX || axis == Scene::MapAxis::NegativeX;
            const double minimum = alongX ? transform.WorldMinX : transform.WorldMinZ;
            const double maximum = alongX ? transform.WorldMaxX : transform.WorldMaxZ;
            const double span = maximum - minimum;
            // 両端の差があふれる地図でも、分子と分母を半分にすれば幅の比を保てる。
            const double scale = std::isfinite(span) ? 1.0 : 0.5;
            const double scaledSpan = std::isfinite(span) ? span : maximum * scale - minimum * scale;
            const double radiusUV = radiusMeters * scale / scaledSpan;
            if (!std::isfinite(centerUV) || !std::isfinite(radiusUV))
            {
                return {0, count};
            }

            // 遠い原点でセル中心が同じワールド座標へ丸まる場合も、候補を取りこぼさない。
            constexpr double roundoff = 4.0 * std::numeric_limits<double>::epsilon();
            const double worldRounding = std::max(std::abs(minimum), std::abs(maximum)) * roundoff * scale;
            const double marginUV = worldRounding / scaledSpan + std::max(std::abs(centerUV), radiusUV) * roundoff;
            const double first = std::floor((centerUV - radiusUV - marginUV) * count) - 1.0;
            const double end = std::ceil((centerUV + radiusUV + marginUV) * count) + 1.0;
            const double limit = static_cast<double>(count);
            return {static_cast<uint32_t>(std::clamp(first, 0.0, limit)),
                    static_cast<uint32_t>(std::clamp(end, 0.0, limit))};
        }

        size_t WordIndex(uint32_t wordsPerRow, uint32_t column, uint32_t row)
        {
            return static_cast<size_t>(row) * wordsPerRow + column / BitsPerWord;
        }

        uint64_t CellMask(uint32_t column)
        {
            return uint64_t{1} << (column % BitsPerWord);
        }

        bool ReadUInt32(JsonValue value, uint32_t& out)
        {
            if (!value.IsIntegerLiteral() || value.AsNumber() < 0.0 || value.AsNumber() > UINT32_MAX)
            {
                return false;
            }
            out = value.AsUInt32();
            return true;
        }
    }

    bool DiscoveredGrid::Initialize(const Scene::MapTransform& transform, uint32_t width, uint32_t height,
                                    Container::String* outError)
    {
        if (!Scene::ValidateMapTransform(transform, outError))
        {
            return false;
        }
        if (width == 0 || height == 0 || static_cast<uint64_t>(width) * height > UINT32_MAX)
        {
            return Fail(outError, "格子の幅と高さを正にし、セルの総数を32ビットの件数に収めてください。");
        }

        const uint32_t wordsPerRow = (width - 1) / BitsPerWord + 1;
        Container::VariableArray<uint64_t> words;
        if (height > words.max_size() / wordsPerRow)
        {
            return Fail(outError, "格子のビット列が確保できる長さを超えています。");
        }
        try
        {
            words.resize(static_cast<size_t>(wordsPerRow) * height, 0);
        }
        catch (const std::bad_alloc&)
        {
            return Fail(outError, "格子のビット列を確保できません。");
        }
        m_Words.swap(words);
        m_Transform = transform;
        m_Width = width;
        m_Height = height;
        m_WordsPerRow = wordsPerRow;
        m_bDirty = false;
        return true;
    }

    uint32_t DiscoveredGrid::Reveal(double worldX, double worldZ, double radiusMeters)
    {
        if (!IsInitialized() || !std::isfinite(worldX) || !std::isfinite(worldZ) ||
            !std::isfinite(radiusMeters) || radiusMeters < 0.0)
        {
            return 0;
        }
        const Scene::MapUV uv = Scene::WorldToMapUV(m_Transform, worldX, worldZ);
        const CellRange columns = CandidateRange(m_Transform, m_Transform.RightAxis, uv.U, radiusMeters, m_Width);
        const CellRange rows = CandidateRange(m_Transform, m_Transform.UpAxis, uv.V, radiusMeters, m_Height);
        if (columns.Begin == columns.End || rows.Begin == rows.End)
        {
            return 0;
        }
        const double radiusSquared = radiusMeters * radiusMeters;
        const bool useSquaredDistance = std::isnormal(radiusSquared);
        uint32_t added = 0;
        for (uint32_t row = rows.Begin; row < rows.End; ++row)
        {
            const double v = (row + 0.5) / m_Height;
            for (uint32_t column = columns.Begin; column < columns.End; ++column)
            {
                uint64_t& word = m_Words[WordIndex(m_WordsPerRow, column, row)];
                const uint64_t mask = CellMask(column);
                if ((word & mask) != 0)
                {
                    continue;
                }
                const Scene::MapWorldXZ center = Scene::MapUVToWorld(m_Transform, {(column + 0.5) / m_Width, v});
                const double dx = center.X - worldX;
                const double dz = center.Z - worldZ;
                // 半径の二乗が表現範囲を外れる場合は距離を直接比べる。
                const bool inside = useSquaredDistance ? dx * dx + dz * dz <= radiusSquared
                                                       : std::hypot(dx, dz) <= radiusMeters;
                if (inside)
                {
                    word |= mask;
                    ++added;
                }
            }
        }
        if (added != 0)
        {
            m_bDirty = true;
        }
        return added;
    }

    bool DiscoveredGrid::IsRevealed(uint32_t column, uint32_t row) const
    {
        return column < GetWidth() && row < GetHeight() &&
               (m_Words[WordIndex(m_WordsPerRow, column, row)] & CellMask(column)) != 0;
    }

    uint32_t DiscoveredGrid::CountRevealed() const
    {
        uint32_t count = 0;
        for (uint64_t word : m_Words)
        {
            count += std::popcount(word);
        }
        return count;
    }

    void DiscoveredGrid::Clear()
    {
        for (uint64_t& word : m_Words)
        {
            if (word != 0)
            {
                word = 0;
                m_bDirty = true;
            }
        }
    }

    void DiscoveredGrid::BuildRuns(Container::VariableArray<DiscoveredGridRun>& out) const
    {
        out.clear();
        for (uint32_t row = 0; row < GetHeight(); ++row)
        {
            uint32_t column = 0;
            while (column < m_Width)
            {
                if (!IsRevealed(column, row))
                {
                    ++column;
                    continue;
                }
                const uint32_t start = column++;
                while (column < m_Width && IsRevealed(column, row))
                {
                    ++column;
                }
                out.push_back({row, start, column - start});
            }
        }
    }

    void DiscoveredGrid::WriteJsonFields(JsonWriter& writer) const
    {
        writer.WriteInt64("version", FormatVersion);
        writer.BeginArray("grid");
        writer.WriteNumberElement(GetWidth());
        writer.WriteNumberElement(GetHeight());
        writer.EndArray();
        writer.BeginArray("runs");
        Container::VariableArray<DiscoveredGridRun> runs;
        BuildRuns(runs);
        for (const DiscoveredGridRun& run : runs)
        {
            writer.BeginArray();
            writer.WriteNumberElement(run.Row);
            writer.WriteNumberElement(run.Start);
            writer.WriteNumberElement(run.Length);
            writer.EndArray();
        }
        writer.EndArray();
    }

    Container::String DiscoveredGrid::ToJson() const
    {
        if (!IsInitialized())
        {
            return {};
        }
        JsonWriter writer;
        writer.BeginObject();
        WriteJsonFields(writer);
        writer.EndObject();
        return writer.IsComplete() ? writer.ToString() : Container::String{};
    }

    bool DiscoveredGrid::ReadJson(const JsonValue& object, Container::String* outError)
    {
        if (!IsInitialized() || !object.IsObject())
        {
            return Fail(outError, "初期化した格子に JSON オブジェクトを指定してください。");
        }
        const JsonValue version = object.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != FormatVersion)
        {
            return Fail(outError, "発見済み格子の版が不正です。");
        }
        const JsonValue grid = object.FindMember("grid");
        uint32_t width, height;
        if (grid.GetArraySize() != 2 || !ReadUInt32(grid.GetArrayElement(0), width) ||
            !ReadUInt32(grid.GetArrayElement(1), height) || width != m_Width || height != m_Height)
        {
            return Fail(outError, "発見済み格子の寸法が不正か、現在の寸法と異なります。");
        }
        const JsonValue runs = object.FindMember("runs");
        if (!runs.IsArray())
        {
            return Fail(outError, "発見済み格子の runs には配列を指定してください。");
        }
        Container::VariableArray<uint64_t> words;
        try
        {
            words.resize(m_Words.size(), 0);
        }
        catch (const std::bad_alloc&)
        {
            return Fail(outError, "読み込み用のビット列を確保できません。");
        }
        for (size_t index = 0; index < runs.GetArraySize(); ++index)
        {
            const JsonValue run = runs.GetArrayElement(index);
            uint32_t row, start, length;
            if (run.GetArraySize() != 3 || !ReadUInt32(run.GetArrayElement(0), row) ||
                !ReadUInt32(run.GetArrayElement(1), start) || !ReadUInt32(run.GetArrayElement(2), length) ||
                row >= height || start >= width || length == 0 || length > width - start)
            {
                return Fail(outError, "発見済み格子のランの形式または範囲が不正です。");
            }
            for (uint32_t column = start; column < start + length; ++column)
            {
                words[WordIndex(m_WordsPerRow, column, row)] |= CellMask(column);
            }
        }
        m_Words.swap(words);
        m_bDirty = false;
        if (outError)
        {
            outError->clear();
        }
        return true;
    }

    bool DiscoveredGrid::FromJsonText(const Container::String& text, Container::String* outError)
    {
        JsonDocument document;
        if (!JsonDocument::TryParse(text, document))
        {
            return Fail(outError, "発見済み格子の JSON を解析できません。");
        }
        return ReadJson(document.GetRoot(), outError);
    }
}
