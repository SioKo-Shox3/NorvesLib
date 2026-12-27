// ラスタのIBLとパストレーサーが共有するsplit-sum DFG LUTの読み込みと生成。
#include "Rendering/DfgLut.h"

#include "Debug/StartupProfile.h"
#include "Container/VariableArray.h"
#include "Engine/NorvesEngine.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    namespace Detail
    {
        void BuildDfgLutHalfData(uint16_t* outData)
        {
            constexpr float PI = 3.14159265359f;

            Container::VariableArray<float> halfVectors(DfgLutSampleCount * 3, 0.0f);

            for (uint32_t y = 0; y < DfgLutSize; ++y)
            {
                const float roughness = (static_cast<float>(y) + 0.5f) /
                                        static_cast<float>(DfgLutSize);

                for (uint32_t i = 0; i < DfgLutSampleCount; ++i)
                {
                    // Hammersley列
                    float u = static_cast<float>(i) / static_cast<float>(DfgLutSampleCount);
                    uint32_t bits = i;
                    bits = (bits << 16u) | (bits >> 16u);
                    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
                    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
                    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
                    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
                    float v = static_cast<float>(bits) * 2.3283064365386963e-10f;

                    // GGXの重点的標本化
                    float a = roughness * roughness;
                    float phi = 2.0f * PI * u;
                    float cosTheta = std::sqrt((1.0f - v) / (1.0f + (a * a - 1.0f) * v));
                    float sinTheta = std::sqrt(1.0f - cosTheta * cosTheta);

                    halfVectors[i * 3] = sinTheta * std::cos(phi);
                    halfVectors[i * 3 + 1] = sinTheta * std::sin(phi);
                    halfVectors[i * 3 + 2] = cosTheta;
                }

                for (uint32_t x = 0; x < DfgLutSize; ++x)
                {
                    const float NdotV = (static_cast<float>(x) + 0.5f) /
                                        static_cast<float>(DfgLutSize);

                    // 接空間の視線（N = (0,0,1)）
                    float Vx = std::sqrt(1.0f - NdotV * NdotV);
                    float Vy = 0.0f;
                    float Vz = NdotV;

                    float A = 0.0f;
                    float B = 0.0f;

                    for (uint32_t i = 0; i < DfgLutSampleCount; ++i)
                    {
                        const float Hx = halfVectors[i * 3];
                        const float Hy = halfVectors[i * 3 + 1];
                        const float Hz = halfVectors[i * 3 + 2];

                        // HでVを反射してLを得る
                        float VdotH = Vx * Hx + Vy * Hy + Vz * Hz;
                        float Lx = 2.0f * VdotH * Hx - Vx;
                        float Ly = 2.0f * VdotH * Hy - Vy;
                        float Lz = 2.0f * VdotH * Hz - Vz;
                        (void)Lx;
                        (void)Ly;

                        float NdotL = (std::max)(Lz, 0.0f);
                        float NdotH = (std::max)(Hz, 0.0f);
                        VdotH = (std::max)(VdotH, 0.0f);

                        if (NdotL > 0.0f)
                        {
                            // IBL用のSmith GGX: k = roughness^2 / 2
                            float k = (roughness * roughness) / 2.0f;
                            float G_V = NdotV / (NdotV * (1.0f - k) + k);
                            float G_L = NdotL / (NdotL * (1.0f - k) + k);
                            float G = G_V * G_L;

                            float G_Vis = (G * VdotH) / (NdotH * NdotV + 0.0001f);
                            float Fc = std::pow(1.0f - VdotH, 5.0f);

                            A += (1.0f - Fc) * G_Vis;
                            B += Fc * G_Vis;
                        }
                    }

                    A /= static_cast<float>(DfgLutSampleCount);
                    B /= static_cast<float>(DfgLutSampleCount);

                    // 有効範囲へ丸める
                    A = (std::max)(0.0f, (std::min)(1.0f, A));
                    B = (std::max)(0.0f, (std::min)(1.0f, B));

                    size_t idx = (static_cast<size_t>(y) * DfgLutSize + x) * 2;
                    outData[idx + 0] = FloatToHalfRne(A);
                    outData[idx + 1] = FloatToHalfRne(B);
                }
            }
        }

        bool TryReadBakedDfgLut(const Container::String& path, uint16_t* outData, Container::String& outReason)
        {
            Container::VariableArray<uint8_t> bytes;
            const auto result = Platform::ReadFileBytes(path, bytes, DfgLutFileBytes);
            if (!result.bSuccess && result.Kind != Platform::FileErrorKind::TooLarge)
            {
                outReason = result.Message;
                return false;
            }
            if (result.Kind == Platform::FileErrorKind::TooLarge || bytes.size() != DfgLutFileBytes)
            {
                outReason = "ファイルの長さが一致しません";
                return false;
            }

            DfgLutHeader header;
            std::memcpy(&header, bytes.data(), sizeof(header));
            const auto& expected = ExpectedDfgLutHeader;
            if (std::memcmp(header.Magic, expected.Magic, sizeof(header.Magic)) != 0)
            {
                outReason = "見出しのマジックが一致しません";
                return false;
            }
            if (header.Size != expected.Size)
            {
                outReason = "見出しの一辺の長さが一致しません";
                return false;
            }
            if (header.SampleCount != expected.SampleCount)
            {
                outReason = "見出しの試料数が一致しません";
                return false;
            }
            if (header.Format != expected.Format)
            {
                outReason = "見出しの画素形式が一致しません";
                return false;
            }
            if (header.GeneratorVersion != expected.GeneratorVersion)
            {
                outReason = "見出しの生成バージョンが一致しません";
                return false;
            }

            std::memcpy(outData, bytes.data() + sizeof(header), DfgLutPayloadBytes);
            return true;
        }
    }

    namespace
    {
        // 積分結果を保持する固定長の表。破棄時に解放する資源を持たない。
        struct DfgLutTable
        {
            uint16_t Values[Detail::DfgLutValueCount] = {};

            DfgLutTable()
            {
                Debug::ScopedStartupStage stage(Debug::StartupStageNames::DfgLut);
                const auto path = GEngine.GetRuntimePaths().ResolveAssetPath(Container::String(DfgLutAssetPath));
                Container::String reason;
                const bool bLoaded = Detail::TryReadBakedDfgLut(path, Values, reason);
                if (!bLoaded)
                {
                    Detail::BuildDfgLutHalfData(Values);
                }
                stage.SetSuccess();
                if (!bLoaded)
                {
                    NORVES_LOG_WARNING("DfgLut", "焼いた DFG LUT「%s」を読み込めなかったため、CPU で計算しました。%s",
                                       path.c_str(), reason.c_str());
                }
            }
        };
    }

    const uint16_t* GetDfgLutHalfData()
    {
        static const DfgLutTable table;
        return table.Values;
    }
}
