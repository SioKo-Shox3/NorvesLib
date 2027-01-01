// パッケージ内の NVVAT v0 を開き、フレーム表に記録された範囲からメッシュを復元する。
#include "Asset/CookedMeshSequenceReader.h"

#include "Asset/AssetSystem.h"

#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        bool IsCompleteRead(const AssetReadResult& read, uint64_t size)
        {
            return read.Succeeded() && read.BytesRead == size && read.Blob.GetSize() == size;
        }
    } // 無名名前空間

    CookedMeshSequenceOpenResult CookedMeshSequenceReader::Open(
        const AssetSystem& assets, Container::AnsiStringView logicalPath, Container::AnsiStringView variant)
    {
        using Status = CookedMeshSequenceOpenStatus;
        using ParseStatus = CookedMeshSequenceParseStatus;
        namespace Format = CookedMeshSequenceFormatV0;

        Close();
        const auto resolved = assets.FindCookedVariant(logicalPath, AssetKind::World, variant);
        if (resolved.Status == AssetManifestResolveStatus::InvalidRequest)
        {
            return {.Status = Status::InvalidPath, .Reason = "論理パスまたはバリアントが不正です。"};
        }
        if (resolved.ShouldUseLooseFallback())
        {
            return {.Status = Status::NotCooked, .Reason = "指定したメッシュ列のクック済み資産がありません。"};
        }
        if (!resolved.ShouldUseCooked())
        {
            return {.Status = Status::InvalidManifest, .Reason = "資産のマニフェストが不正です。"};
        }

        // World には複数の形式があるため、別の資産ならパッケージを開く前に断る。
        const auto& reference = resolved.Reference;
        if (reference.Format != Format::ManifestFormat)
        {
            return {.Status = Status::FormatMismatch, .Reason = "format が nvvat.v0 と一致しません。"};
        }
        if (reference.EntryType != Format::PackageEntryType)
        {
            return {.Status = Status::FormatMismatch, .Reason = "entry_type が Vat0 と一致しません。"};
        }
        if (reference.CookedVersion != Format::Version)
        {
            return {.Status = Status::FormatMismatch, .Reason = "cooked_version が 0 と一致しません。"};
        }

        AssetCookedRange range;
        Container::AnsiString reason;
        if (!assets.TryResolveCookedRange(logicalPath, AssetKind::World, range, &reason, variant))
        {
            return {.Status = Status::PackageFailed, .Reason = std::move(reason)};
        }
        if (range.Size < Format::HeaderSize)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = ParseStatus::TruncatedHeader,
                    .Reason = "エントリが NVVAT のヘッダより短いため読み込めません。"};
        }
        if (range.Size > UINT64_MAX - range.BaseOffset)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = ParseStatus::SectionOutOfRange,
                    .Reason = "エントリの終端が表現できる範囲を超えています。"};
        }

        const auto& reader = assets.GetCookedFileReader();
        const auto header = reader.ReadRange(range.Request, range.BaseOffset, Format::HeaderSize);
        if (!IsCompleteRead(header, Format::HeaderSize))
        {
            return {.Status = Status::ReadFailed,
                    .Reason = header.Reason.empty() ? "ヘッダを最後まで読めませんでした。" : header.Reason};
        }
        uint64_t indexSize = 0;
        const auto status = TryGetCookedMeshSequenceIndexSize(header.Blob.GetSpan(), indexSize);
        if (status != ParseStatus::Success)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = status, .Reason = "NVVAT のヘッダが不正です。"};
        }
        if (indexSize < Format::HeaderSize || indexSize > range.Size || indexSize > SIZE_MAX)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = ParseStatus::SectionOutOfRange,
                    .Reason = "フレーム表の終端が読み込める範囲を超えています。"};
        }

        const auto index = reader.ReadRange(range.Request, range.BaseOffset, static_cast<size_t>(indexSize));
        if (!IsCompleteRead(index, indexSize))
        {
            return {.Status = Status::ReadFailed,
                    .Reason = index.Reason.empty() ? "フレーム表を最後まで読めませんでした。" : index.Reason};
        }
        auto parsed = ParseCookedMeshSequenceIndex(index.Blob.GetSpan());
        if (!parsed.Succeeded())
        {
            return {.Status = Status::ParseFailed, .ParseStatus = parsed.Status, .Frame = parsed.Frame,
                    .Reason = "NVVAT のヘッダまたはフレーム表が不正です。"};
        }
        if (parsed.Info.FileSize != range.Size)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = ParseStatus::FileSizeMismatch,
                    .Reason = "ヘッダの FileSize がエントリの大きさと一致しません。"};
        }

        m_FileReader = reader;
        m_Request = std::move(range.Request);
        m_BaseOffset = range.BaseOffset;
        m_Info = std::move(parsed.Info);
        return {.Status = Status::Success, .Reason = {}};
    }

    void CookedMeshSequenceReader::Close()
    {
        *this = {};
    }

    bool CookedMeshSequenceReader::IsOpen() const noexcept
    {
        // 有効な列には必ず 1 件以上のフレームがある。
        return !m_Info.Frames.empty();
    }

    const CookedMeshSequenceInfo& CookedMeshSequenceReader::GetInfo() const noexcept
    {
        return m_Info;
    }

    CookedMeshSequenceFrameReadResult CookedMeshSequenceReader::ReadFrame(
        uint32_t frame, CookedMeshSequenceDecodedFrame& outFrame) const
    {
        using Status = CookedMeshSequenceFrameReadStatus;
        outFrame.Vertices.clear();
        outFrame.Indices.clear();
        if (!IsOpen())
        {
            return {.Status = Status::NotOpen};
        }
        if (frame >= m_Info.Frames.size())
        {
            return {.Status = Status::FrameIndexOutOfRange};
        }

        const auto& record = m_Info.Frames[frame];
        if (record.IsEmpty())
        {
            return {.Status = Status::Success};
        }
        if (record.Offset > m_Info.FileSize || record.Size > m_Info.FileSize - record.Offset || record.Size > SIZE_MAX)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = CookedMeshSequenceParseStatus::SectionOutOfRange};
        }
        const auto read = m_FileReader.ReadRange(m_Request, m_BaseOffset + record.Offset, static_cast<size_t>(record.Size));
        if (!IsCompleteRead(read, record.Size))
        {
            return {.Status = Status::ReadFailed};
        }

        // TryResolveCookedRange が AssetVerifyMode に従って検証を済ませる。
        // 繰り返し再生のたびにハッシュを計算し直さず、構造は毎回検査する。
        constexpr bool bVerifyHash = false;
        const auto status = DecodeCookedMeshSequenceFrame(m_Info, frame, read.Blob.GetSpan(), bVerifyHash, outFrame);
        if (status != CookedMeshSequenceParseStatus::Success)
        {
            return {.Status = Status::ParseFailed, .ParseStatus = status};
        }
        return {.Status = Status::Success};
    }
} // namespace NorvesLib::Core::Asset
