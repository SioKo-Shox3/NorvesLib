// ラスタのIBLとパストレーサーが共有するsplit-sum DFG LUTの読み込みと生成。
#pragma once

#include "Container/String.h"
#include "Math/HalfFloat.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // 共有の半精度変換を、既存の呼び出し元のためにこの名前空間でも公開する。
    using ::NorvesLib::Math::FloatToHalfRne;

    /** @brief DFG LUTの一辺（横=NdotV、縦=roughness） */
    inline constexpr uint32_t DfgLutSize = 256u;

    /** @brief LUT各画素を積分するHammersley試料数 */
    inline constexpr uint32_t DfgLutSampleCount = 4096u;

    /**
     * @brief 積分の式・定数を変えたらこの版を上げて焼き直す。
     * AssetCook --bake-dfg-lut --out Assets/Lighting/DfgLutGgxSmith256.bin
     */
    inline constexpr uint32_t DfgLutGeneratorVersion = 1u;
    inline constexpr const char* DfgLutAssetPath = "Lighting/DfgLutGgxSmith256.bin";

    namespace Detail
    {
        struct DfgLutHeader
        {
            char Magic[8];
            uint32_t Size;
            uint32_t SampleCount;
            uint32_t Format;
            uint32_t GeneratorVersion;
        };
        static_assert(sizeof(DfgLutHeader) == 24);

        inline constexpr DfgLutHeader ExpectedDfgLutHeader =
        {
            {'N', 'D', 'F', 'G', '0', '0', '0', '1'},
            DfgLutSize,
            DfgLutSampleCount,
            1u, // R16G16_FLOAT
            DfgLutGeneratorVersion
        };
        inline constexpr size_t DfgLutValueCount = DfgLutSize * DfgLutSize * 2;
        inline constexpr size_t DfgLutPayloadBytes = DfgLutValueCount * sizeof(uint16_t);
        inline constexpr size_t DfgLutFileBytes = sizeof(DfgLutHeader) + DfgLutPayloadBytes;

        void BuildDfgLutHalfData(uint16_t* outData);

        /** @brief 読み込みに失敗した場合は outData を変更せず、理由を outReason に返す。 */
        bool TryReadBakedDfgLut(const Container::String& path, uint16_t* outData, Container::String& outReason);
    }

    /**
     * @brief GGX（Smith k=roughness^2/2）のsplit-sum係数A・BをR16G16_FLOATで並べたLUTを返す。
     *
     * 画素(x, y)はNdotV=(x+0.5)/Size、roughness=(y+0.5)/Sizeの積分値で、
     * 1画素は(A, B)の2要素（全体でSize*Size*2要素）。ラスタとパストレーサーは同じ値を使い、
     * 多重散乱補償 1+F0(1-Ess)/Ess（Ess=A+B）とエネルギー分配を一致させる。
     * 初回の呼び出しで事前に焼いた表を読み込み、読めない場合だけ CPU で積分する。以後は同じ表を返す。
     */
    const uint16_t* GetDfgLutHalfData();
}
