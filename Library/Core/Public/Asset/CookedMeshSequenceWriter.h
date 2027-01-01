#pragma once

// メッシュをフレームごとに量子化し、nvvat.v0 のバイト列を作る。
#include "Asset/CookedMeshSequenceFormat.h"

namespace NorvesLib::Core::Asset
{
    enum class CookedMeshSequenceWriteStatus : uint8_t
    {
        Success,
        InvalidFrameRate,
        UnknownMaterial,
        TooManyFrames,
        InvalidVertexCount,
        InvalidIndexCount,
        InvalidPosition,
        InvalidVelocity,
        UnexpectedVelocity,
        InvalidNormal,
        IndexOutOfRange,
        EmptySequence,
    };

    struct CookedMeshSequenceWriteDesc
    {
        /// 分子と分母はともに正とし、書き出すときに約分する。
        uint32_t FpsNumerator = 30;
        uint32_t FpsDenominator = 1;
        CookedMeshSequenceMaterial Material = CookedMeshSequenceMaterial::Opaque;
        /// 無効なときに 0 以外の速度を渡すと AddFrame は失敗する。
        bool bHasVelocity = false;
    };

    /// 原因となる要素がない場合の値。
    inline constexpr uint32_t CookedMeshSequenceNoElement = UINT32_MAX;

    struct CookedMeshSequenceWriteResult
    {
        CookedMeshSequenceWriteStatus Status = CookedMeshSequenceWriteStatus::Success;
        /// 頂点の番号。IndexOutOfRange の場合は indices 内の位置。どちらも 0 から数える。
        uint32_t Element = CookedMeshSequenceNoElement;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedMeshSequenceWriteStatus::Success;
        }
    };

    /// 入力を借りるのは AddFrame の間だけ。設定の誤りは AddFrame と Finish の両方で返す。
    class CookedMeshSequenceWriter
    {
    public:
        explicit CookedMeshSequenceWriter(const CookedMeshSequenceWriteDesc& desc);

        /// 物体座標系で上は +Y、位置はメートル、速度はメートル毎秒で表す。
        /// 時計回りが表で、外向きの法線は cross(p2 - p0, p1 - p0) の向き。
        /// glTF と Math/IsoSurface.h の出力は逆向きなので、各三角形の 2 番目と 3 番目の番号を入れ替えてから渡す。
        /// 両方の列が空なら空のフレームを追加する。失敗時は追加済みのフレームを変えない。
        [[nodiscard]] CookedMeshSequenceWriteResult AddFrame(
            Container::Span<const CookedMeshSequenceVertex> vertices, Container::Span<const uint32_t> indices);

        /// 空のフレームも含めた追加済みのフレーム数を返す。
        [[nodiscard]] uint32_t GetFrameCount() const noexcept;

        /// 現在の列を何度でも書き出せる。書き出した後も追加できる。
        /// 空でないフレームがなければ EmptySequence を返す。失敗時は outBytes を空にする。
        [[nodiscard]] CookedMeshSequenceWriteStatus Finish(Container::VariableArray<uint8_t>& outBytes) const;

    private:
        struct EncodedFrame
        {
            CookedMeshSequenceFrame Record;
            Container::VariableArray<uint8_t> Bytes;
        };

        CookedMeshSequenceWriteDesc m_Desc;
        CookedMeshSequenceWriteStatus m_DescStatus = CookedMeshSequenceWriteStatus::Success;
        Container::VariableArray<EncodedFrame> m_Frames;
    };

    [[nodiscard]] const char* GetCookedMeshSequenceWriteStatusName(CookedMeshSequenceWriteStatus status) noexcept;
} // namespace NorvesLib::Core::Asset
