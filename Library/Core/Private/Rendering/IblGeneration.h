// 正距円筒の放射輝度から IBL 用の資源を生成する。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::RHI
{
    class IDevice;
    class ICommandList;
}

namespace NorvesLib::Core::Asset
{
    struct CookedEnvironmentData;
}

namespace NorvesLib::Core::Rendering
{
    class FrameResourceLane;
    class ShaderManager;

    inline constexpr uint32_t IblWorkingWidth = 256u;
    inline constexpr uint32_t IblWorkingHeight = 128u;
    inline constexpr uint32_t IblDiffuseWidth = 64u;
    inline constexpr uint32_t IblDiffuseHeight = 32u;
    inline constexpr uint32_t IblPrefilterMipCount = 9u;
    inline constexpr uint32_t IblPrefilterSampleCount = 1024u;

    // EnvironmentMapSource.cpp の HDR 読み込み・換算、ComputeIblCpuData の計算、
    // または SerializeIblCpuData のデータの並びを変えたら、この版を上げる。
    inline constexpr uint32_t IblDerivedDataVersion = 1u;

    /// 装置に依存しない IBL の計算結果。
    struct IblCpuData
    {
        Container::VariableArray<uint16_t> Environment; // RGBA16F、EnvironmentWidth × EnvironmentHeight、行 y = 0 から
        uint32_t EnvironmentWidth = 0u;
        uint32_t EnvironmentHeight = 0u;
        Container::VariableArray<uint16_t> Diffuse; // RGBA16F、IblDiffuseWidth × IblDiffuseHeight
        Container::VariableArray<uint16_t> PrefilterMips[IblPrefilterMipCount]; // ミップ m は max(1, W >> m) × max(1, H >> m)
        float AverageIrradiance[3] = {};
        bool bValid = false;
    };

    /// 線形放射輝度（RGBA32F）を検査し、半精度化・再標本化・拡散積分・GGX 前フィルタ・平均照度を計算する。
    /// 装置には触れず、別々の出力に対して複数のワーカーから同時に呼べる。
    /// 失敗時は配列を空、寸法と平均照度を 0、bValid を false にする。
    bool ComputeIblCpuData(const Container::VariableArray<float>& sourceData,
                           uint32_t sourceWidth,
                           uint32_t sourceHeight,
                           IblCpuData& outData);

    /// 寸法、ミップ数、平均照度、原画、拡散、全ミップをリトルエンディアンで書き出す。
    /// 失敗時は出力を空にする。
    bool SerializeIblCpuData(const IblCpuData& data, Container::VariableArray<uint8_t>& outBytes);

    /// 寸法、ミップ数、平均照度、全長を確認して復元する。失敗時は ComputeIblCpuData と同じ空の状態にする。
    bool DeserializeIblCpuData(Container::Span<const uint8_t> bytes, IblCpuData& outData);

    /// CPU の計算結果から RGBA16F の IBL テクスチャを作成し、同期的にアップロードする。
    /// RenderThread でコマンド記録の外から呼ぶ。
    /// 無効な結果・配列サイズの不一致・作成失敗時は出力を空、平均照度を 0 にして false を返す。
    bool UploadIblResources(RHI::IDevice* device,
                            const IblCpuData& data,
                            const char* environmentName,
                            const char* diffuseName,
                            const char* prefilterName,
                            RHI::TexturePtr& outEnvironment,
                            RHI::TexturePtr& outDiffuse,
                            RHI::TexturePtr& outPrefilter,
                            float outAverageIrradiance[3]);

    /// cook 済みの環境の 3 枚を同期的にアップロードし、プリフィルタのミップ 0 から全球の平均照度を求める。
    /// RenderThread でコマンド記録の外から呼ぶ。失敗時は出力を空、平均照度を 0 にし、理由を outReason に入れて false を返す。
    bool UploadCookedIblResources(RHI::IDevice* device,
                                  const Asset::CookedEnvironmentData& environment,
                                  const char* environmentName,
                                  const char* diffuseName,
                                  const char* prefilterName,
                                  RHI::TexturePtr& outEnvironment,
                                  RHI::TexturePtr& outDiffuse,
                                  RHI::TexturePtr& outPrefilter,
                                  float outAverageIrradiance[3],
                                  Container::AnsiString& outReason);

    /// 正距円筒の線形放射輝度（RGBA32F、行 y = 0 が天頂）から IBL 資源を生成する。
    /// 出力は RGBA16F の環境（入力と同じ大きさ、1 ミップ）、
    /// 拡散照度（IblDiffuseWidth × IblDiffuseHeight、余弦で重み付けした全球の積分）、
    /// 鏡面の前フィルタ（IblWorkingWidth × IblWorkingHeight、IblPrefilterMipCount 段、GGX）、
    /// 強度を掛ける前の全球の平均照度である。
    /// 一定の入力では、拡散が π × 放射輝度、鏡面が放射輝度となることを照合する。
    /// 失敗した場合は出力を空、平均照度を 0 にして false を返す。
    /// ITexture::Update で同期的にアップロードするため、RenderThread でコマンド記録の外から呼ぶ。
    bool CreateIblResources(RHI::IDevice* device,
                            const Container::VariableArray<float>& sourceData,
                            uint32_t sourceWidth,
                            uint32_t sourceHeight,
                            const char* environmentName,
                            const char* diffuseName,
                            const char* prefilterName,
                            RHI::TexturePtr& outEnvironment,
                            RHI::TexturePtr& outDiffuse,
                            RHI::TexturePtr& outPrefilter,
                            float outAverageIrradiance[3]);

    /// 全ミップをゼロで初期化し、ShaderResource 状態の永続的な混ぜ先を作る。
    /// 同期的にアップロードするため、RenderThread でコマンド記録の外から呼ぶ。
    /// 作成や初期化に失敗したときは nullptr を返す。
    RHI::TexturePtr CreateSkyCloudBlendOutputTexture(RHI::IDevice* device,
                                                     uint32_t width,
                                                     uint32_t height,
                                                     uint32_t mipLevels,
                                                     const char* name);

    /// 晴天のキー a・b と単位曇天の入力、およびハンドルを維持する混ぜ先。
    struct SkyCloudBlendTarget
    {
        RHI::TexturePtr ClearA;       // 晴天のキー a
        RHI::TexturePtr ClearB;       // 晴天のキー b（a と同じテクスチャでもよい）
        RHI::TexturePtr UnitOvercast; // 単位曇天（方位に依らないのでずらさない）
        RHI::TexturePtr Output;       // 永続の混ぜ先
    };

    /// 晴天のキーごとの重み・経度のずらしと、単位曇天の色付きの重み。
    struct SkyCloudBlendInputWeights
    {
        float ClearWeightA = 1.0f;
        float ClearWeightB = 0.0f;
        Math::Vector3 OvercastWeight = Math::Vector3::Zero; // 単位曇天の重み × 曇天の色味
        float ShiftA = 0.0f; // キー a の u のずらし（幅に対する割合。出力の u でキーの u - ShiftA を読む）
        float ShiftB = 0.0f; // キー b の u のずらし
    };

    /// フレームの持ち主から定数と記述子を借り、空と IBL の混ぜを記録する。
    class SkyCloudBlendRecorder final
    {
    public:
        SkyCloudBlendRecorder() = default;
        SkyCloudBlendRecorder(const SkyCloudBlendRecorder&) = delete;
        SkyCloudBlendRecorder& operator=(const SkyCloudBlendRecorder&) = delete;

        bool Initialize(RHI::IDevice* device, ShaderManager* shaderManager);
        void Shutdown();
        bool IsReady() const;

        /// グラフの Declare で呼び、各出力の全ミップについて定数と記述子を借りて束ねる。
        /// 全入力は同じ大きさの読み取り可能な 2D テクスチャとし、晴天のキー a・b のミップ数をそろえる。
        /// 単位曇天のミップ数は晴天以上、出力のミップ数は晴天と同じにする。
        /// 出力は RGBA16F の読み書き可能な 2D テクスチャとし、全対象の入力・他の出力と重複させない。
        /// 重みとずらしは有限値に限り、ずらしを 0 以上 1 未満にそろえて晴天の u だけを回り込ませる。
        /// a の重みが 1、b と曇天の重みが 0、そろえた a のずらしが 0 なら a をそのまま写す印を渡す。
        /// 空の入力集合は準備する仕事がない成功として扱う。再度呼ぶと前の準備は捨て、失敗時も準備を空にする。
        bool Prepare(FrameResourceLane& lane,
                     const SkyCloudBlendTarget* targets,
                     size_t targetCount,
                     const SkyCloudBlendInputWeights& weights);

        bool HasPrepared() const;

        /// 借りたフレームの Execute で呼ぶ。入力は ShaderResource のまま読み、
        /// グラフが UnorderedAccess に移した出力へ書き、全出力を ShaderResource に戻す。
        /// 呼び手はグラフに書き込みと最終状態を宣言する。記録後は準備を空にする。
        void Record(RHI::ICommandList& commands);

    private:
        struct PreparedDispatch
        {
            RHI::DescriptorSetPtr DescriptorSet;
            uint32_t Width = 0u;
            uint32_t Height = 0u;
        };

        RHI::ShaderPtr m_Shader;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::PipelinePtr m_Pipeline;
        RHI::SamplerPtr m_Sampler;
        Container::VariableArray<PreparedDispatch> m_Dispatches;
        Container::VariableArray<RHI::TexturePtr> m_Outputs;
    };
}
