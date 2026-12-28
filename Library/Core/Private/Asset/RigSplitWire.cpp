#include "Asset/RigSplitWire.h"
#include "Animation/RigRootFrame.h"
#include "Asset/RigSplitAllocationTestAccess.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "Asset/CookedSkeletalWireFormat.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
namespace NorvesLib::Core::Skeletal::SplitWire
{
    namespace C = Container;
    uint32_t U32(View b, size_t o)
    {
        return uint32_t(b[o]) | (uint32_t(b[o + 1]) << 8) | (uint32_t(b[o + 2]) << 16) | (uint32_t(b[o + 3]) << 24);
    }
    uint64_t U64(View b, size_t o)
    {
        return U32(b, o) | (uint64_t(U32(b, o + 4)) << 32);
    }
    float F32(View b, size_t o)
    {
        return std::bit_cast<float>(U32(b, o));
    }
    double F64(View b, size_t o)
    {
        return std::bit_cast<double>(U64(b, o));
    }
    void W32(Bytes& b, size_t o, uint32_t v)
    {
        for (unsigned i = 0; i < 4; ++i)
        {
            b[o + i] = uint8_t(v >> (8 * i));
        }
    }
    void W64(Bytes& b, size_t o, uint64_t v)
    {
        W32(b, o, uint32_t(v));
        W32(b, o + 4, uint32_t(v >> 32));
    }
    void WF(Bytes& b, size_t o, float v)
    {
        W32(b, o, std::bit_cast<uint32_t>(v));
    }
    bool Zero(View b, size_t first, size_t last)
    {
        return first <= last && last <= b.size() &&
               std::all_of(b.begin() + first, b.begin() + last, [](uint8_t v) { return v == 0; });
    }
    View ViewOf(const Bytes& b)
    {
        return {b.data(), b.size()};
    }
    View NameView(const C::AnsiString& s)
    {
        return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
    }
    bool NameLess(const C::AnsiString& a, const C::AnsiString& b)
    {
        const int order = std::memcmp(a.data(), b.data(), std::min(a.size(), b.size()));
        return order < 0 || (order == 0 && a.size() < b.size());
    }
    bool NativeName(const C::AnsiString& name, C::String& out)
    {
        using Char = C::String::value_type;
        const auto m = Asset::MeasureSkeletalNameDecoding<Char>(2, NameView(name));
        if (!m.Succeeded())
        {
            return false;
        }
        C::VariableArray<Char> units(m.CodeUnitCount);
        if (!Asset::DecodeSkeletalWireName(2, NameView(name), C::Span<Char>{units.data(), units.size()}).Succeeded())
        {
            return false;
        }
        out = C::String(C::StringView(units.data(), units.size()));
        return true;
    }
    bool ValidName(const C::AnsiString& name, const RigV1Limits& limits)
    {
        return !name.empty() && name.size() <= limits.MaxNameBytes &&
               Asset::MeasureSkeletalNameDecoding<char>(2, NameView(name)).Succeeded();
    }
    bool ReadName(View strings, uint64_t offset, uint32_t size, C::AnsiString& out, const RigV1Limits& limits)
    {
        if (!size || size > limits.MaxNameBytes || offset > strings.size() || size > strings.size() - offset)
        {
            return false;
        }
        const View part{strings.data() + offset, size};
        if (!Asset::MeasureSkeletalNameDecoding<char>(2, part).Succeeded())
        {
            return false;
        }
        out = C::AnsiString(C::AnsiStringView(reinterpret_cast<const char*>(part.data()), part.size()));
        return true;
    }
    RigV1Status PreflightName(View strings, uint64_t offset, uint32_t size, const RigV1Limits& limits,
                              uint64_t& remaining, bool bAllowEmpty)
    {
        if (!size)
        {
            return bAllowEmpty && offset == 0 ? RigV1Status::Success : RigV1Status::InvalidName;
        }
        if (size > limits.MaxNameBytes || size > remaining)
        {
            return RigV1Status::LimitExceeded;
        }
        if (offset > strings.size() || size > strings.size() - offset ||
            !Asset::MeasureSkeletalNameDecoding<char>(2, {strings.data() + offset, size}).Succeeded())
        {
            return RigV1Status::InvalidName;
        }
        remaining -= size;
        return RigV1Status::Success;
    }
    uint64_t AppendName(Bytes& bytes, const C::AnsiString& name)
    {
        const uint64_t offset = bytes.size();
        for (unsigned char c : name)
        {
            bytes.push_back(c);
        }
        return offset;
    }
    void WriteRest(Bytes& b, size_t o, const SkeletalRestTransform& r)
    {
        const float f[] = {r.Translation.X, r.Translation.Y, r.Translation.Z, r.Rotation.X, r.Rotation.Y,
                           r.Rotation.Z,    r.Rotation.W,    r.Scale.X,       r.Scale.Y,    r.Scale.Z};
        for (size_t i = 0; i < 10; ++i)
        {
            WF(b, o + i * 4, f[i]);
        }
    }
    SkeletalRestTransform ReadRest(View b, size_t o)
    {
        SkeletalRestTransform r;
        r.Translation = {F32(b, o), F32(b, o + 4), F32(b, o + 8)};
        r.Rotation = {F32(b, o + 12), F32(b, o + 16), F32(b, o + 20), F32(b, o + 24)};
        r.Scale = {F32(b, o + 28), F32(b, o + 32), F32(b, o + 36)};
        return r;
    }
    namespace
    {
        bool KnownRoleTable(uint32_t code, RigImportProfile profile)
        {
            constexpr uint32_t codes[] = {Four('S', 'T', 'R', 'S'), Four('T', 'J', 'N', 'T'), Four('R', 'S', 'E', 'T'),
                                          Four('A', 'R', 'S', 'T'), Four('R', 'O', 'O', 'T'), Four('S', 'R', 'E', 'F'),
                                          Four('V', 'E', 'R', 'T'), Four('I', 'N', 'D', 'X'), Four('I', 'B', 'M', 'S'),
                                          Four('M', 'N', 'G', 'T'), Four('S', 'U', 'B', 'M'), Four('M', 'S', 'L', 'T'),
                                          Four('M', 'A', 'T', 'S'), Four('C', 'L', 'I', 'P'), Four('C', 'H', 'A', 'N'),
                                          Four('S', 'A', 'M', 'P'), Four('S', 'O', 'C', 'K'), Four('L', 'O', 'D', 'S'),
                                          Four('P', 'A', 'R', 'T'), Four('S', 'U', 'R', 'F'), Four('V', 'E', 'X', 'T')};
            return (IsStaticRootFrameProfile(profile) && code == Four('A', 'F', 'R', 'M')) ||
                   std::find(std::begin(codes), std::end(codes), code) != std::end(codes);
        }
    } // namespace
    RigV1Status ReadEnvelope(View b, uint32_t role, C::Span<Section> expected, const RigV1Limits& limits,
                             RigImportProfile profile, RigEntryVerification verification)
    {
        if (!IsValidRigProfileLimits(profile, limits) || !b.data() || expected.empty() || expected.size() > 16 ||
            (role != 1 && role != 2) || !IsSupportedRigImportProfile(profile))
        {
            return RigV1Status::InvalidInput;
        }
        if (b.size() > limits.MaxWireBytes)
        {
            return RigV1Status::LimitExceeded;
        }
        if (b.size() < 256 || std::memcmp(b.data(), "NVSKELv1", 8) != 0)
        {
            return RigV1Status::BadWire;
        }
        if (U32(b, 12) != 1 || U32(b, 20) != role || U32(b, 64) != uint32_t(profile) || U32(b, 68) != 1)
        {
            return RigV1Status::UnsupportedVersion;
        }
        const uint32_t count = U32(b, 28);
        size_t required = 0;
        for (const auto& section : expected)
            if (section.Required)
                ++required;
        if (U32(b, 8) != 256 || U32(b, 16) != 0x01020304 || U32(b, 24) || count < required || count > 16 ||
            U64(b, 32) != 256 || U64(b, 40) != b.size() || !Zero(b, 72, 256) || 256ull + count * 32ull > b.size())
        {
            return RigV1Status::BadWire;
        }
        if (!verification.bVerified && U64(b, 48) != RigBytesHash({b.data() + 256, b.size() - 256}))
        {
            return RigV1Status::HashMismatch;
        }
        Section directory[16]{}, resolved[16]{};
        bool found[16]{};
        bool bUnsupported = false;
        for (uint32_t i = 0; i < count; ++i)
        {
            const size_t o = 256 + i * 32;
            Section s{U32(b, o), U32(b, o + 24), U32(b, o + 28), U64(b, o + 8), U64(b, o + 16)};
            const auto flags = U32(b, o + 4);
            if (flags > 1 || s.Offset < 256ull + count * 32ull || s.Offset % 16 || s.Offset > b.size() ||
                s.Size > b.size() - s.Offset || !s.Record || uint64_t(s.Record) * s.Count != s.Size)
            {
                return RigV1Status::BadWire;
            }
            for (uint32_t j = 0; j < i; ++j)
            {
                if (directory[j].Code == s.Code)
                {
                    return RigV1Status::BadWire;
                }
            }
            size_t index = expected.size();
            for (size_t j = 0; j < expected.size(); ++j)
            {
                if (s.Code == expected[j].Code)
                {
                    index = j;
                    break;
                }
            }
            if (index < expected.size())
            {
                if (flags != (expected[index].Required ? 1u : 0u) || s.Record != expected[index].Record)
                {
                    return RigV1Status::BadWire;
                }
                s.Required = expected[index].Required;
                resolved[index] = s;
                found[index] = true;
            }
            else
            {
                bUnsupported = bUnsupported || flags == 1 || KnownRoleTable(s.Code, profile);
            }
            directory[i] = s;
        }
        // 未知optionalも整列・padding・重複・範囲を先に確認する。
        std::sort(directory, directory + count, [](const Section& a, const Section& c)
                  { return a.Offset < c.Offset || (a.Offset == c.Offset && a.Size < c.Size); });
        uint64_t end = 256ull + count * 32ull;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& s = directory[i];
            if (s.Offset < end || s.Offset - end >= 16 || !Zero(b, size_t(end), size_t(s.Offset)))
            {
                return RigV1Status::BadWire;
            }
            end = s.Offset + s.Size;
        }
        if (b.size() - end >= 16 || !Zero(b, size_t(end), b.size()))
        {
            return RigV1Status::BadWire;
        }
        if (bUnsupported)
        {
            return RigV1Status::UnsupportedSection;
        }
        for (size_t i = 0; i < expected.size(); ++i)
        {
            if (!found[i] && expected[i].Required)
            {
                return RigV1Status::BadWire;
            }
        }
        for (size_t i = 0; i < expected.size(); ++i)
        {
            if (found[i])
                expected[i] = resolved[i];
            else
            {
                expected[i].Offset = 0;
                expected[i].Size = 0;
                expected[i].Count = 0;
            }
        }
        return RigV1Status::Success;
    }
    RigV1Status WriteEnvelope(uint32_t role, uint64_t skeletonId, C::Span<const OutputSection> sections, Bytes& out,
                              const RigV1Limits& limits, RigImportProfile profile)
    {
        if (!IsSupportedRigImportProfile(profile) || !IsValidRigProfileLimits(profile, limits) || sections.empty() ||
            sections.size() > 16 || (role != 1 && role != 2))
        {
            return RigV1Status::InvalidInput;
        }
        uint64_t total = 256 + sections.size() * 32;
        for (const auto& s : sections)
        {
            if (!s.Record || s.Data.size() % s.Record || s.Data.size() / s.Record > UINT32_MAX)
            {
                return RigV1Status::InvalidInput;
            }
            total = ((total + 15) & ~uint64_t{15}) + s.Data.size();
            if (total > limits.MaxWireBytes)
            {
                return RigV1Status::LimitExceeded;
            }
        }
        Bytes bytes(size_t(total), 0);
        std::memcpy(bytes.data(), "NVSKELv1", 8);
        W32(bytes, 8, 256);
        W32(bytes, 12, 1);
        W32(bytes, 16, 0x01020304);
        W32(bytes, 20, role);
        W32(bytes, 28, uint32_t(sections.size()));
        W64(bytes, 32, 256);
        W64(bytes, 40, total);
        W64(bytes, 56, skeletonId);
        W32(bytes, 64, uint32_t(profile));
        W32(bytes, 68, 1);
        size_t cursor = 256 + sections.size() * 32;
        for (size_t i = 0; i < sections.size(); ++i)
        {
            const auto& s = sections[i];
            cursor = (cursor + 15) & ~size_t{15};
            const size_t o = 256 + i * 32;
            W32(bytes, o, s.Code);
            W32(bytes, o + 4, s.Required ? 1 : 0);
            W64(bytes, o + 8, cursor);
            W64(bytes, o + 16, s.Data.size());
            W32(bytes, o + 24, s.Record);
            W32(bytes, o + 28, uint32_t(s.Data.size() / s.Record));
            if (!s.Data.empty())
            {
                std::memcpy(bytes.data() + cursor, s.Data.data(), s.Data.size());
            }
            cursor += s.Data.size();
        }
        W64(bytes, 48, RigBytesHash({bytes.data() + 256, bytes.size() - 256}));
        out = std::move(bytes);
        return RigV1Status::Success;
    }
    RigV1Status ValidateSurfaceSampleTable(C::Span<const SurfaceSampleRecord> samples, uint32_t vertexCount)
    {
        if (samples.empty() || samples.size() > MaximumSurfaceSampleCount)
        {
            return RigV1Status::LimitExceeded;
        }
        if (!samples.data())
        {
            return RigV1Status::InvalidInput;
        }
        for (const auto& sample : samples)
        {
            if (!IsValidSurfaceSampleRecord(sample, vertexCount))
            {
                return RigV1Status::BadWire;
            }
        }
        return RigV1Status::Success;
    }

    RigV1Status ReadSurfaceSampleTable(View bytes, const Section& surface, uint32_t vertexCount,
                                       C::VariableArray<SurfaceSampleRecord>& out)
    {
        if (surface.Offset == 0 && surface.Size == 0 && surface.Count == 0)
        {
            out = C::VariableArray<SurfaceSampleRecord>{};
            return RigV1Status::Success;
        }
        if (!surface.Count || surface.Count > MaximumSurfaceSampleCount)
        {
            return RigV1Status::LimitExceeded;
        }
        if (!bytes.data() || surface.Record != SurfaceSampleRecordBytes || !surface.Offset ||
            surface.Size != uint64_t(surface.Count) * SurfaceSampleRecordBytes ||
            surface.Offset > bytes.size() || surface.Size > bytes.size() - surface.Offset)
        {
            return RigV1Status::BadWire;
        }

        C::VariableArray<SurfaceSampleRecord> candidate;
        candidate.resize(surface.Count);
        for (size_t i = 0; i < candidate.size(); ++i)
        {
            const size_t offset = size_t(surface.Offset) + i * SurfaceSampleRecordBytes;
            for (size_t word = 0; word < 4; ++word)
            {
                candidate[i].Words[word] = U32(bytes, offset + word * 4);
            }
            if (!IsValidSurfaceSampleRecord(candidate[i], vertexCount))
            {
                return RigV1Status::BadWire;
            }
        }
        out = std::move(candidate);
        return RigV1Status::Success;
    }

    RigV1Status WriteSurfaceSampleTable(C::Span<const SurfaceSampleRecord> samples, Bytes& out)
    {
        const auto status = ValidateSurfaceSampleTable(samples, SurfaceSampleMaxVertexIndex + 1u);
        if (status != RigV1Status::Success)
        {
            return status;
        }
        Bytes candidate(samples.size() * SurfaceSampleRecordBytes, 0);
        for (size_t i = 0; i < samples.size(); ++i)
        {
            const size_t offset = i * SurfaceSampleRecordBytes;
            for (size_t word = 0; word < 4; ++word)
            {
                W32(candidate, offset + word * 4, samples[i].Words[word]);
            }
        }
        out = std::move(candidate);
        return RigV1Status::Success;
    }

    RigV1Status ReadVertexExtraTable(View bytes, const Section& section, uint32_t vertexCount, uint32_t& outFlags,
                                     C::VariableArray<Rendering::MeshVertexExtra>& out)
    {
        if (!section.Offset && !section.Size && !section.Count)
        {
            out = C::VariableArray<Rendering::MeshVertexExtra>{};
            outFlags = 0;
            return RigV1Status::Success;
        }
        constexpr size_t stride = Asset::SkeletalVertexExtraWire::RecordSize;
        if (!bytes.data() || !section.Offset || section.Record != stride || !vertexCount ||
            section.Count != uint64_t(vertexCount) + 1 || section.Size != uint64_t(section.Count) * stride ||
            section.Offset > bytes.size() || section.Size > bytes.size() - section.Offset)
        {
            return RigV1Status::BadWire;
        }
        const size_t header = size_t(section.Offset);
        const uint32_t flags = U32(bytes, header);
        if (!flags || (flags & ~Asset::SkeletalVertexExtraWire::KnownFlags) != 0 ||
            U32(bytes, header + 4) != vertexCount || !Zero(bytes, header + 8, header + stride))
        {
            return RigV1Status::BadWire;
        }
        C::VariableArray<Rendering::MeshVertexExtra> candidate(vertexCount);
        for (size_t i = 0; i < candidate.size(); ++i)
        {
            const size_t offset = header + (i + 1) * stride;
            if (!Asset::TryReadSkeletalVertexExtraRecord(bytes.data() + offset, candidate[i]))
            {
                return RigV1Status::BadWire;
            }
        }
        out = std::move(candidate);
        outFlags = flags;
        return RigV1Status::Success;
    }

    RigV1Status WriteVertexExtraTable(C::Span<const Rendering::MeshVertexExtra> extras, uint32_t flags, Bytes& out)
    {
        constexpr size_t stride = Asset::SkeletalVertexExtraWire::RecordSize;
        if (extras.empty() || extras.size() >= UINT32_MAX || extras.size() >= SIZE_MAX / stride)
        {
            return RigV1Status::LimitExceeded;
        }
        if (!extras.data() || !Asset::IsValidSkeletalVertexExtras(extras, flags, extras.size()))
        {
            return RigV1Status::InvalidInput;
        }
        out.resize((extras.size() + 1) * stride);
        W32(out, 0, flags);
        W32(out, 4, uint32_t(extras.size()));
        W64(out, 8, 0);
        for (size_t i = 0; i < extras.size(); ++i)
        {
            Asset::WriteSkeletalVertexExtraRecord(out.data() + (i + 1) * stride, extras[i]);
        }
        return RigV1Status::Success;
    }

    RigV1Status WriteSkinLodTables(const SkinLodTablesV1& tables, Bytes& lods, Bytes& parts)
    {
        if (&lods == &parts || tables.Lods.empty() != tables.Parts.empty())
        {
            return RigV1Status::InvalidInput;
        }
        if (tables.Lods.size() > MaximumSkinLodCount || tables.Parts.size() > MaximumSkinPartCount ||
            uint64_t(tables.Lods.size()) * uint64_t(tables.Parts.size()) > MaximumSkinPartLodRangeCount)
        {
            return RigV1Status::LimitExceeded;
        }
        for (const auto& part : tables.Parts)
        {
            if (part.JointBounds.size() > MaximumSkinPartJointCount)
            {
                return RigV1Status::LimitExceeded;
            }
            if (part.JointBounds.empty())
            {
                return RigV1Status::InvalidInput;
            }
        }

        Bytes lodBytes(tables.Lods.size() * 16, 0);
        Bytes partBytes(tables.Parts.size() * 528, 0);
        for (size_t i = 0; i < tables.Lods.size(); ++i)
        {
            const size_t offset = i * 16;
            W32(lodBytes, offset, tables.Lods[i].TriangleCount);
            WF(lodBytes, offset + 4, tables.Lods[i].MaxError);
        }
        for (size_t i = 0; i < tables.Parts.size(); ++i)
        {
            const auto& part = tables.Parts[i];
            const size_t offset = i * 528;
            W32(partBytes, offset, part.SubMeshIndex);
            W32(partBytes, offset + 4, uint32_t(part.JointBounds.size()));
            for (size_t k = 0; k < tables.Lods.size(); ++k)
            {
                W32(partBytes, offset + 16 + k * 8, part.LodRanges[k].FirstIndex);
                W32(partBytes, offset + 20 + k * 8, part.LodRanges[k].IndexCount);
            }
            for (size_t j = 0; j < part.JointBounds.size(); ++j)
            {
                const auto& bounds = part.JointBounds[j];
                const size_t jointOffset = offset + 80 + j * 28;
                W32(partBytes, jointOffset, bounds.JointIndex);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    WF(partBytes, jointOffset + 4 + axis * 4, bounds.Min[axis]);
                    WF(partBytes, jointOffset + 16 + axis * 4, bounds.Max[axis]);
                }
            }
        }
        lods = std::move(lodBytes);
        parts = std::move(partBytes);
        return RigV1Status::Success;
    }

    RigV1Status ReadSkinLodTables(View bytes, const Section& lods, const Section& parts, SkinLodTablesV1& out)
    {
        const bool bLodsAbsent = lods.Offset == 0 && lods.Size == 0 && lods.Count == 0;
        const bool bPartsAbsent = parts.Offset == 0 && parts.Size == 0 && parts.Count == 0;
        if (bLodsAbsent != bPartsAbsent)
        {
            return RigV1Status::BadWire;
        }
        if (bLodsAbsent)
        {
            out = SkinLodTablesV1{};
            return RigV1Status::Success;
        }
        if (!lods.Count || lods.Count > MaximumSkinLodCount || !parts.Count || parts.Count > MaximumSkinPartCount ||
            uint64_t(lods.Count) * parts.Count > MaximumSkinPartLodRangeCount)
        {
            return RigV1Status::LimitExceeded;
        }
        if (!bytes.data() || lods.Record != 16 || parts.Record != 528 || !lods.Offset || !parts.Offset ||
            lods.Size != uint64_t(lods.Count) * 16 || parts.Size != uint64_t(parts.Count) * 528 ||
            lods.Offset > bytes.size() || lods.Size > bytes.size() - lods.Offset ||
            parts.Offset > bytes.size() || parts.Size > bytes.size() - parts.Offset)
        {
            return RigV1Status::BadWire;
        }

        SkinLodTablesV1 candidate;
        candidate.Lods.resize(lods.Count);
        for (size_t i = 0; i < candidate.Lods.size(); ++i)
        {
            const size_t offset = size_t(lods.Offset) + i * 16;
            if (!Zero(bytes, offset + 8, offset + 16))
            {
                return RigV1Status::BadWire;
            }
            candidate.Lods[i].TriangleCount = U32(bytes, offset);
            candidate.Lods[i].MaxError = F32(bytes, offset + 4);
        }
        candidate.Parts.resize(parts.Count);
        for (size_t i = 0; i < candidate.Parts.size(); ++i)
        {
            const size_t offset = size_t(parts.Offset) + i * 528;
            const uint32_t count = U32(bytes, offset + 4);
            if (!count || count > MaximumSkinPartJointCount)
            {
                return RigV1Status::LimitExceeded;
            }
            if (!Zero(bytes, offset + 8, offset + 16) ||
                !Zero(bytes, offset + 16 + size_t(lods.Count) * 8, offset + 80) ||
                !Zero(bytes, offset + 80 + size_t(count) * 28, offset + 528))
            {
                return RigV1Status::BadWire;
            }
            auto& part = candidate.Parts[i];
            part.SubMeshIndex = U32(bytes, offset);
            for (size_t k = 0; k < candidate.Lods.size(); ++k)
            {
                part.LodRanges[k].FirstIndex = U32(bytes, offset + 16 + k * 8);
                part.LodRanges[k].IndexCount = U32(bytes, offset + 20 + k * 8);
            }
            part.JointBounds.resize(count);
            for (size_t j = 0; j < part.JointBounds.size(); ++j)
            {
                auto& bounds = part.JointBounds[j];
                const size_t jointOffset = offset + 80 + j * 28;
                bounds.JointIndex = U32(bytes, jointOffset);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    bounds.Min[axis] = F32(bytes, jointOffset + 4 + axis * 4);
                    bounds.Max[axis] = F32(bytes, jointOffset + 16 + axis * 4);
                }
            }
        }
        out = std::move(candidate);
        return RigV1Status::Success;
    }

    RigV1Status ValidateSkinLodTables(const SkinLodTablesV1& tables, C::Span<const uint32_t> allIndices,
                                     C::Span<const SkeletalSubMesh> subMeshes, uint64_t vertexCount,
                                     uint32_t jointCount)
    {
        if (tables.IsEmpty())
        {
            return RigV1Status::Success;
        }
        if (tables.Lods.empty() || tables.Parts.empty())
        {
            return RigV1Status::InvalidInput;
        }
        if (tables.Lods.size() > MaximumSkinLodCount || tables.Parts.size() > MaximumSkinPartCount ||
            uint64_t(tables.Lods.size()) * uint64_t(tables.Parts.size()) > MaximumSkinPartLodRangeCount)
        {
            return RigV1Status::LimitExceeded;
        }
        if (!allIndices.data() || !subMeshes.data() || subMeshes.empty() || subMeshes.size() > tables.Parts.size())
        {
            return RigV1Status::InvalidInput;
        }

        uint64_t totalIndexCount = 0;
        for (const auto& lod : tables.Lods)
        {
            if (!lod.TriangleCount || !std::isfinite(lod.MaxError) || lod.MaxError < 0.0f)
            {
                return RigV1Status::InvalidInput;
            }
            totalIndexCount += uint64_t(lod.TriangleCount) * 3;
        }
        if (totalIndexCount != allIndices.size())
        {
            return RigV1Status::InvalidInput;
        }
        const uint64_t lod0IndexCount = uint64_t(tables.Lods[0].TriangleCount) * 3;
        uint64_t submeshIndexCount = 0;
        for (const auto& subMesh : subMeshes)
        {
            submeshIndexCount += subMesh.IndexCount;
        }
        if (submeshIndexCount != lod0IndexCount)
        {
            return RigV1Status::InvalidInput;
        }

        for (const auto& part : tables.Parts)
        {
            if (part.SubMeshIndex >= subMeshes.size())
            {
                return RigV1Status::InvalidInput;
            }
            if (part.JointBounds.size() > MaximumSkinPartJointCount)
            {
                return RigV1Status::LimitExceeded;
            }
            if (part.JointBounds.empty())
            {
                return RigV1Status::InvalidInput;
            }
            for (size_t k = tables.Lods.size(); k < MaximumSkinLodCount; ++k)
            {
                if (part.LodRanges[k].FirstIndex || part.LodRanges[k].IndexCount)
                {
                    return RigV1Status::InvalidInput;
                }
            }
            for (size_t j = 0; j < part.JointBounds.size(); ++j)
            {
                const auto& bounds = part.JointBounds[j];
                if (bounds.JointIndex >= jointCount || (j && bounds.JointIndex <= part.JointBounds[j - 1].JointIndex))
                {
                    return RigV1Status::InvalidInput;
                }
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    if (!std::isfinite(bounds.Min[axis]) || !std::isfinite(bounds.Max[axis]) ||
                        bounds.Min[axis] > bounds.Max[axis])
                    {
                        return RigV1Status::InvalidInput;
                    }
                }
            }
        }

        uint64_t lodStart = 0;
        for (size_t k = 0; k < tables.Lods.size(); ++k)
        {
            const uint64_t lodEnd = lodStart + uint64_t(tables.Lods[k].TriangleCount) * 3;
            uint64_t next = lodStart;
            for (const auto& part : tables.Parts)
            {
                const auto& range = part.LodRanges[k];
                if (range.FirstIndex != next || range.IndexCount % 3 != 0)
                {
                    return RigV1Status::InvalidInput;
                }
                next += range.IndexCount;
            }
            if (next != lodEnd)
            {
                return RigV1Status::InvalidInput;
            }
            lodStart = lodEnd;
        }

        size_t partIndex = 0;
        for (size_t subIndex = 0; subIndex < subMeshes.size(); ++subIndex)
        {
            if (partIndex == tables.Parts.size() || tables.Parts[partIndex].SubMeshIndex != subIndex ||
                tables.Parts[partIndex].LodRanges[0].FirstIndex != subMeshes[subIndex].IndexStart)
            {
                return RigV1Status::InvalidInput;
            }
            do
            {
                ++partIndex;
            } while (partIndex < tables.Parts.size() && tables.Parts[partIndex].SubMeshIndex == subIndex);
            const auto& last = tables.Parts[partIndex - 1].LodRanges[0];
            if (uint64_t(last.FirstIndex) + last.IndexCount !=
                uint64_t(subMeshes[subIndex].IndexStart) + subMeshes[subIndex].IndexCount)
            {
                return RigV1Status::InvalidInput;
            }
        }
        if (partIndex != tables.Parts.size())
        {
            return RigV1Status::InvalidInput;
        }

        for (const uint32_t index : allIndices)
        {
            if (uint64_t(index) >= vertexCount)
            {
                return RigV1Status::InvalidInput;
            }
        }
        if (tables.Lods.size() > 1)
        {
            C::VariableArray<uint8_t> lod0Vertices(size_t(vertexCount), 0);
            for (size_t i = 0; i < size_t(lod0IndexCount); ++i)
            {
                lod0Vertices[allIndices[i]] = 1;
            }
            for (size_t i = size_t(lod0IndexCount); i < allIndices.size(); ++i)
            {
                if (!lod0Vertices[allIndices[i]])
                {
                    return RigV1Status::InvalidInput;
                }
            }
        }
        return RigV1Status::Success;
    }

    RigV1Status ReadTopology(View b, View strings, const Section& section, const RigV1Limits& limits, RigTopology& out)
    {
        if (!section.Count || section.Count > limits.MaxJoints)
        {
            return RigV1Status::LimitExceeded;
        }
        uint64_t remaining = limits.MaxStringBytes;
        for (uint32_t i = 0; i < section.Count; ++i)
        {
            const size_t o = size_t(section.Offset) + i * 24;
            const auto status = PreflightName(strings, U64(b, o), U32(b, o + 8), limits, remaining);
            if (status != RigV1Status::Success)
            {
                return status;
            }
        }
        Detail::ObserveSplitAllocation("topology_owned");
        C::VariableArray<SkeletalJoint> joints(section.Count);
        C::AnsiString previous;
        uint32_t roots = 0;
        for (uint32_t i = 0; i < section.Count; ++i)
        {
            const size_t o = size_t(section.Offset) + i * 24;
            C::AnsiString name;
            if (!ReadName(strings, U64(b, o), U32(b, o + 8), name, limits) || (i && !NameLess(previous, name)) ||
                U64(b, o + 16) != RigBytesHash(NameView(name)) || !NativeName(name, joints[i].Name))
            {
                return RigV1Status::InvalidName;
            }
            joints[i].ParentIndex = std::bit_cast<int32_t>(U32(b, o + 12));
            if (joints[i].ParentIndex == -1)
            {
                ++roots;
            }
            previous = std::move(name);
        }
        if (roots != 1)
        {
            return RigV1Status::UnsupportedProfile;
        }
        RigTopology candidate;
        const auto status = BuildRigTopology({joints.data(), joints.size()}, limits, candidate);
        if (status != RigV1Status::Success)
        {
            return status;
        }
        if (candidate.SkeletonId != U64(b, 56))
        {
            return RigV1Status::HashMismatch;
        }
        out = std::move(candidate);
        return RigV1Status::Success;
    }
    void WriteTopology(const RigTopology& topology, Bytes& strings, Bytes& joints)
    {
        joints.resize(topology.Joints.size() * 24, 0);
        for (size_t i = 0; i < topology.Joints.size(); ++i)
        {
            const auto& j = topology.Joints[i];
            const size_t o = i * 24;
            W64(joints, o, AppendName(strings, j.Name));
            W32(joints, o + 8, uint32_t(j.Name.size()));
            W32(joints, o + 12, uint32_t(j.ParentIndex));
            W64(joints, o + 16, RigBytesHash(NameView(j.Name)));
        }
    }
    uint64_t RootIdentityHash()
    {
        uint8_t bytes[64]{};
        // 1.0fのLE表現。未初期化paddingやhost endianをhashしない。
        for (size_t i = 0; i < 4; ++i)
        {
            bytes[i * 20 + 2] = 0x80;
            bytes[i * 20 + 3] = 0x3f;
        }
        return RigBytesHash({bytes, 64});
    }
} // namespace NorvesLib::Core::Skeletal::SplitWire
