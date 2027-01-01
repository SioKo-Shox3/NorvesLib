#pragma once

// NVVAT v0 のヘッダとフレーム表を保持し、指定されたフレームだけを読み出す。
#include "Asset/AssetFileReader.h"
#include "Asset/AssetManifest.h"
#include "Asset/CookedMeshSequenceFormat.h"
#include "Container/String.h"
#include "Container/StringView.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    class AssetSystem;

    enum class CookedMeshSequenceOpenStatus : uint8_t
    {
        Success,
        InvalidPath,
        NotCooked,
        InvalidManifest,
        FormatMismatch,
        PackageFailed,
        ReadFailed,
        ParseFailed,
    };

    struct CookedMeshSequenceOpenResult
    {
        CookedMeshSequenceOpenStatus Status = CookedMeshSequenceOpenStatus::InvalidPath;
        CookedMeshSequenceParseStatus ParseStatus = CookedMeshSequenceParseStatus::Success;
        uint32_t Frame = CookedMeshSequenceNoFrame;
        Container::AnsiString Reason;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedMeshSequenceOpenStatus::Success;
        }
    };

    enum class CookedMeshSequenceFrameReadStatus : uint8_t
    {
        Success,
        NotOpen,
        FrameIndexOutOfRange,
        ReadFailed,
        ParseFailed,
    };

    struct CookedMeshSequenceFrameReadResult
    {
        CookedMeshSequenceFrameReadStatus Status = CookedMeshSequenceFrameReadStatus::NotOpen;
        CookedMeshSequenceParseStatus ParseStatus = CookedMeshSequenceParseStatus::Success;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedMeshSequenceFrameReadStatus::Success;
        }
    };

    class CookedMeshSequenceReader final
    {
    public:
        /// 開き直しに失敗した場合も、前の資産は閉じる。開いた後は assets を破棄してもよい。
        [[nodiscard]] CookedMeshSequenceOpenResult Open(
            const AssetSystem& assets, Container::AnsiStringView logicalPath,
            Container::AnsiStringView variant = AssetManifest::DefaultVariant);
        void Close();
        [[nodiscard]] bool IsOpen() const noexcept;

        /// 閉じている間は空の情報を返す。次の Open または Close で内容が変わる。
        [[nodiscard]] const CookedMeshSequenceInfo& GetInfo() const noexcept;

        /// 別々の outFrame を渡せば複数のスレッドから同時に呼べる。Open・Close とは同時に呼べない。
        /// 空のフレームを読んだ場合と読み込みに失敗した場合は、outFrame を空にする。
        [[nodiscard]] CookedMeshSequenceFrameReadResult ReadFrame(
            uint32_t frame, CookedMeshSequenceDecodedFrame& outFrame) const;

    private:
        AssetFileReader m_FileReader{Container::AnsiString{}};
        AssetReadRequest m_Request;
        uint64_t m_BaseOffset = 0;
        CookedMeshSequenceInfo m_Info;
    };
} // namespace NorvesLib::Core::Asset
