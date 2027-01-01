#pragma once

// NVVAT v0 は、フレームごとに頂点数や三角形のつながりが変わるメッシュの列を記録する。
// ヘッダとフレーム表を先に読み、必要なフレームだけを取り出せる。
#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    /// 数値はすべてリトルエンディアン。ファイル内の位置は先頭からのバイト数で表す。
    namespace CookedMeshSequenceFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'V', 'A', 'T', 'v', '0', '\0'};
        inline constexpr uint32_t HeaderSize = 128;
        inline constexpr uint32_t Version = 0;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t FrameRecordSize = 80;
        inline constexpr uint32_t VertexStride = 16;
        inline constexpr uint32_t TriangleStride = 12;
        inline constexpr uint32_t FrameAlignment = 16;
        inline constexpr uint32_t FlagHasVelocity = 1u;
        inline constexpr AssetPackageFourCC PackageEntryType = MakeAssetPackageFourCC('V', 'a', 't', '0');
        inline constexpr char ManifestFormat[] = "nvvat.v0";

        // 壊れた表を読んで巨大な領域を確保しないための仮の上限。
        inline constexpr uint32_t MaxFrameCount = 65536;
        inline constexpr uint32_t MaxFrameVertexCount = 16777216;
        inline constexpr uint32_t MaxFrameTriangleCount = 16777216;

        // 各軸の幅が float であふれず、幅から量子化誤差の上限を求められるようにする。
        inline constexpr float MaxAbsolutePosition = 1000000.0f; // m
        inline constexpr float MaxAbsoluteVelocity = 1000000.0f; // m/s

        /// ヘッダ先頭から各欄までのバイト数。FrameTableOffset の値は 128 で、表はヘッダの直後に置く。
        /// PayloadOffset は表の終わりを 16 の倍数に切り上げた位置。PayloadSize は FileSize - PayloadOffset。
        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t HeaderSize = 8;
            inline constexpr size_t Version = 12;
            inline constexpr size_t EndianMarker = 16;
            inline constexpr size_t Flags = 20;
            inline constexpr size_t FileSize = 24;
            inline constexpr size_t IndexHash = 32;
            inline constexpr size_t FrameTableOffset = 40;
            inline constexpr size_t PayloadOffset = 48;
            inline constexpr size_t PayloadSize = 56;
            inline constexpr size_t FrameCount = 64;
            inline constexpr size_t FrameRecordSize = 68;
            inline constexpr size_t FpsNumerator = 72;
            inline constexpr size_t FpsDenominator = 76;
            inline constexpr size_t Material = 80;
            inline constexpr size_t MaxVertexCount = 84;
            inline constexpr size_t MaxTriangleCount = 88;
            inline constexpr size_t Reserved0 = 92;
            inline constexpr size_t BoundsMin = 96;
            inline constexpr size_t BoundsMax = 108;
            inline constexpr size_t Reserved1 = 120;
        } // namespace HeaderOffset

        /// フレーム表の 1 件の先頭から各欄までのバイト数。フレーム本体は表の順に並ぶ。
        /// 最初の Offset は PayloadOffset。以降は直前の Offset + Size を 16 の倍数に切り上げる。
        /// FileSize も最後のフレームの終わりを同様に切り上げる。隙間はすべて 0 で埋める。
        namespace FrameRecordOffset
        {
            inline constexpr size_t Offset = 0;
            inline constexpr size_t Size = 8;
            inline constexpr size_t Hash = 16;
            inline constexpr size_t VertexCount = 24;
            inline constexpr size_t TriangleCount = 28;
            inline constexpr size_t BoundsMin = 32;
            inline constexpr size_t BoundsMax = 44;
            inline constexpr size_t VelocityMin = 56;
            inline constexpr size_t VelocityMax = 68;
        } // namespace FrameRecordOffset

        /// 頂点の先頭から各欄までのバイト数。幅が 0 の軸の量子化値は 0 とする。
        /// FlagHasVelocity が立っていない列では、速度の範囲も各頂点の速度もすべて 0 とする。
        namespace VertexOffset
        {
            inline constexpr size_t Position = 0; // 符号なし 16 ビット × 3。
            inline constexpr size_t Velocity = 6; // 符号なし 16 ビット × 3。
            inline constexpr size_t Normal = 12;  // 符号付き 16 ビット × 2。
        } // namespace VertexOffset

        static_assert(HeaderOffset::Magic + sizeof(Magic) == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::IndexHash + sizeof(uint64_t) == HeaderOffset::FrameTableOffset);
        static_assert(HeaderOffset::BoundsMax + 3 * sizeof(float) == HeaderOffset::Reserved1);
        static_assert(HeaderOffset::Reserved1 + sizeof(uint64_t) == HeaderSize);
        static_assert(FrameRecordOffset::VelocityMax + 3 * sizeof(float) == FrameRecordSize);
        static_assert(VertexOffset::Position + 3 * sizeof(uint16_t) == VertexOffset::Velocity);
        static_assert(VertexOffset::Velocity + 3 * sizeof(uint16_t) == VertexOffset::Normal);
        static_assert(VertexOffset::Normal + 2 * sizeof(int16_t) == VertexStride);
        static_assert(3 * sizeof(uint32_t) == TriangleStride);
    } // namespace CookedMeshSequenceFormatV0

    enum class CookedMeshSequenceMaterial : uint32_t
    {
        Opaque = 0,
        Translucent = 1,
        Refraction = 2, // 水面と同じ屈折を使う。
    };

    /// 量子化前と復元後の頂点。物体座標系で上は +Y、位置はメートル、速度はメートル毎秒で表す。
    struct CookedMeshSequenceVertex
    {
        float Position[3] = {};
        float Velocity[3] = {};
        float Normal[3] = {0.0f, 1.0f, 0.0f};
    };

    /// 本体は頂点列と、それに続く三角形ごとの頂点番号（uint32_t × 3）からなる。
    /// Size は VertexCount × 16 + TriangleCount × 12 で、隙間を含まない。
    /// Hash は本体の Size バイトの FNV-1a64。空なら AssetPackageFormatV1::ZeroSizePayloadHash。
    /// 空のフレームでは頂点数、三角形数、位置と速度の範囲をすべて 0 にする。
    /// 空でないフレームには頂点が 3 個以上、三角形が 1 個以上必要。
    struct CookedMeshSequenceFrame
    {
        uint64_t Offset = 0;
        uint64_t Size = 0;
        uint64_t Hash = 0;
        uint32_t VertexCount = 0;
        uint32_t TriangleCount = 0;
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
        float VelocityMin[3] = {};
        float VelocityMax[3] = {};

        [[nodiscard]] bool IsEmpty() const noexcept
        {
            return VertexCount == 0 && TriangleCount == 0;
        }
    };

    /// 位置と速度の範囲は各軸で最小値 ≦ 最大値とし、両端は絶対値が上限以内の有限値とする。
    /// 全体の範囲は空でないフレームの範囲を合わせたもの。すべてが空の列は許さない。
    /// GPU の領域を先に確保できるように、頂点数と三角形数はそれぞれ全フレームの最大値を記録する。
    /// フレームレートは既約分数で、時刻はフレーム番号 × FpsDenominator ÷ FpsNumerator 秒。
    struct CookedMeshSequenceInfo
    {
        uint64_t FileSize = 0;
        uint64_t PayloadOffset = 0;
        uint64_t PayloadSize = 0;
        uint32_t FpsNumerator = 0;
        uint32_t FpsDenominator = 0;
        CookedMeshSequenceMaterial Material = CookedMeshSequenceMaterial::Opaque;
        bool bHasVelocity = false;
        uint32_t MaxVertexCount = 0;
        uint32_t MaxTriangleCount = 0;
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
        Container::VariableArray<CookedMeshSequenceFrame> Frames;

        /// 1 フレームの秒数。フレームレートの分子が 0 なら 0 を返す。
        [[nodiscard]] double GetFrameSeconds() const noexcept
        {
            return FpsNumerator == 0 ? 0.0 : static_cast<double>(FpsDenominator) / FpsNumerator;
        }

        /// 最後のフレームの表示時間を含む、列全体の秒数。
        [[nodiscard]] double GetDurationSeconds() const noexcept
        {
            return static_cast<double>(Frames.size()) * GetFrameSeconds();
        }
    };

    /// NVMESH と同じく時計回りが表（RHI::FrontFace::Clockwise）。外向きの法線は cross(p2 - p0, p1 - p0) の向き。
    struct CookedMeshSequenceDecodedFrame
    {
        Container::VariableArray<CookedMeshSequenceVertex> Vertices;
        Container::VariableArray<uint32_t> Indices;
    };

    struct CookedMeshSequenceData
    {
        AssetBlob Source;
        CookedMeshSequenceInfo Info;

        /// 指定したフレームの本体を Source から借りる。範囲外なら空を返す。
        [[nodiscard]] Container::Span<const uint8_t> GetFrameBytes(uint32_t frame) const noexcept;
    };

    enum class CookedMeshSequenceParseStatus : uint8_t
    {
        Success,               // 検査に成功した。
        InvalidBlob,           // 入力が無効か空。
        TruncatedHeader,       // ヘッダが途中で切れている。
        BadMagic,              // 形式の識別子が一致しない。
        UnsupportedVersion,    // 未対応の版。
        EndianMismatch,        // バイト順の識別値が異なる。
        HeaderSizeMismatch,    // ヘッダの長さが異なる。
        RecordSizeMismatch,    // フレーム表の 1 件の長さが異なる。
        UnknownFlags,          // 未定義のフラグがある。
        ReservedFieldNonZero,  // 予約欄に 0 以外の値がある。
        FrameCountOutOfRange,  // フレーム数が 0 か上限を超えている。
        InvalidFrameRate,      // フレームレートが正の既約分数でない。
        UnknownMaterial,       // 未知の材質が指定されている。
        SectionOutOfRange,     // 表か本体の位置や長さが不正か、入力に収まらない。
        FileSizeMismatch,      // 記録されたファイルの長さが実際と異なる。
        IndexHashMismatch,     // ヘッダと表のハッシュが一致しない。
        InvalidFrameCounts,    // 頂点数か三角形数が上限を超えるか、片方だけ 0 か、頂点数が 1 か 2。
        InvalidBounds,         // 全体か各フレームの位置の範囲が条件を満たさないか、空のフレームで 0 でない。
        InvalidVelocityRange,  // 速度の範囲が条件を満たさないか、空のフレームや速度のない列で 0 でない。
        FrameRangeMismatch,    // フレームの位置か長さが規定と異なる。
        EmptySequence,         // すべてのフレームが空。
        SummaryMismatch,       // 全体の範囲か頂点数・三角形数の最大値が表と合わない。
        PaddingNonZero,        // 隙間に 0 以外の値がある。
        FrameIndexOutOfRange,  // 指定されたフレーム番号が範囲外。
        FrameSizeMismatch,     // 渡されたバイト数が表の Size と異なる。
        FrameHashMismatch,     // フレーム本体のハッシュが一致しない。
        InvalidQuantizedValue, // 幅が 0 の軸の量子化値が 0 でない。速度のない列の速度も含む。
        InvalidNormal,         // 法線の符号化値に -32768 がある。
        IndexOutOfRange,       // 三角形の頂点番号が頂点数以上。
    };

    /// 原因を特定のフレームに結び付けられない場合の番号。
    inline constexpr uint32_t CookedMeshSequenceNoFrame = UINT32_MAX;

    struct CookedMeshSequenceParseResult
    {
        CookedMeshSequenceParseStatus Status = CookedMeshSequenceParseStatus::InvalidBlob;
        uint32_t Frame = CookedMeshSequenceNoFrame;
        CookedMeshSequenceData Data;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedMeshSequenceParseStatus::Success;
        }
    };

    struct CookedMeshSequenceIndexParseResult
    {
        CookedMeshSequenceParseStatus Status = CookedMeshSequenceParseStatus::InvalidBlob;
        uint32_t Frame = CookedMeshSequenceNoFrame;
        CookedMeshSequenceInfo Info;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedMeshSequenceParseStatus::Success;
        }
    };

    /// 範囲内の値の往復誤差は、幅 / 131070 に float への丸め誤差を加えた値まで。
    [[nodiscard]] inline uint16_t QuantizeCookedMeshSequenceValue(float value, float minimum, float maximum) noexcept
    {
        if (minimum == maximum)
        {
            return 0;
        }
        const double width = static_cast<double>(maximum) - minimum;
        const double fraction = (static_cast<double>(value) - minimum) / width;
        return static_cast<uint16_t>(std::round(std::clamp(fraction, 0.0, 1.0) * 65535.0));
    }

    [[nodiscard]] inline float DequantizeCookedMeshSequenceValue(uint16_t quantized, float minimum, float maximum) noexcept
    {
        // 両端の桁が大きく違うと幅の計算で上端の値が失われるため、上端はそのまま返す。
        if (quantized == UINT16_MAX)
        {
            return maximum;
        }
        const double width = static_cast<double>(maximum) - minimum;
        const double value = minimum + width * quantized / 65535.0;
        return std::clamp(static_cast<float>(value), minimum, maximum);
    }

    /// シェーダーでも同じ式を使えるように、八面体の z < 0 の部分を正方形の四隅へ折り返す。
    /// 0 の符号は正とする。有限でない法線や長さ 0 の法線では出力を変えない。
    [[nodiscard]] inline bool EncodeCookedMeshSequenceNormal(const float (&normal)[3], int16_t (&out)[2]) noexcept
    {
        const double x = normal[0];
        const double y = normal[1];
        const double z = normal[2];
        const double sum = std::abs(x) + std::abs(y) + std::abs(z);
        if (!std::isfinite(sum) || sum == 0.0)
        {
            return false;
        }

        double octX = x / sum;
        double octY = y / sum;
        if (z < 0.0)
        {
            const double oldX = octX;
            octX = (1.0 - std::abs(octY)) * (oldX < 0.0 ? -1.0 : 1.0);
            octY = (1.0 - std::abs(oldX)) * (octY < 0.0 ? -1.0 : 1.0);
        }
        out[0] = static_cast<int16_t>(std::round(octX * 32767.0));
        out[1] = static_cast<int16_t>(std::round(octY * 32767.0));
        return true;
    }

    /// 折り返しを戻し、長さ 1 の法線を復元する。-32768 は符号化に使わない。
    [[nodiscard]] inline bool DecodeCookedMeshSequenceNormal(const int16_t (&encoded)[2], float (&out)[3]) noexcept
    {
        if (encoded[0] == INT16_MIN || encoded[1] == INT16_MIN)
        {
            return false;
        }

        double x = encoded[0] / 32767.0;
        double y = encoded[1] / 32767.0;
        const double z = 1.0 - std::abs(x) - std::abs(y);
        if (z < 0.0)
        {
            const double oldX = x;
            x = (1.0 - std::abs(y)) * (oldX < 0.0 ? -1.0 : 1.0);
            y = (1.0 - std::abs(oldX)) * (y < 0.0 ? -1.0 : 1.0);
        }
        const double length = std::sqrt(x * x + y * y + z * z);
        out[0] = static_cast<float>(x / length);
        out[1] = static_cast<float>(y / length);
        out[2] = static_cast<float>(z / length);
        return true;
    }

    /// [0, PayloadOffset) の FNV-1a64 を計算する。IndexHash 欄の 8 バイトは 0 とみなす。
    [[nodiscard]] uint64_t ComputeCookedMeshSequenceIndexHash(Container::Span<const uint8_t> headerAndTable) noexcept;

    /// 先頭の 128 バイトだけを検査する。成功時は outSize に PayloadOffset を返し、失敗時は変更しない。
    [[nodiscard]] CookedMeshSequenceParseStatus TryGetCookedMeshSequenceIndexSize(
        Container::Span<const uint8_t> headerBytes, uint64_t& outSize);

    /// [0, PayloadOffset) だけを検査する。呼び出し側で Info.FileSize と実際のファイルの長さを照合する。
    [[nodiscard]] CookedMeshSequenceIndexParseResult ParseCookedMeshSequenceIndex(
        Container::Span<const uint8_t> headerAndTable);

    /// 1 フレームの Size バイトを検査する。頂点番号、法線、幅が 0 の軸は常に、ハッシュは bVerifyHash のときだけ調べる。
    [[nodiscard]] CookedMeshSequenceParseStatus ValidateCookedMeshSequenceFrame(
        const CookedMeshSequenceInfo& info, uint32_t frame, Container::Span<const uint8_t> frameBytes, bool bVerifyHash) noexcept;

    /// ValidateCookedMeshSequenceFrame と同じ検査をして復元する。outFrame の配列は再利用でき、失敗時は空にする。
    [[nodiscard]] CookedMeshSequenceParseStatus DecodeCookedMeshSequenceFrame(
        const CookedMeshSequenceInfo& info, uint32_t frame, Container::Span<const uint8_t> frameBytes,
        bool bVerifyHash, CookedMeshSequenceDecodedFrame& outFrame);

    /// 隙間と全フレームを含むファイル全体を検査する。パッケージで検証済みならフレームのハッシュを再計算しない。
    [[nodiscard]] CookedMeshSequenceParseResult ParseCookedMeshSequence(AssetBlob sourceBlob);

    [[nodiscard]] const char* GetCookedMeshSequenceParseStatusName(CookedMeshSequenceParseStatus status) noexcept;
} // namespace NorvesLib::Core::Asset
