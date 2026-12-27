// ラスタ描画の試料を撮る時刻と画素のずれを決め、試料ごとの画像を平均する。
#pragma once

#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    /// 画素単位のずれと、投影後の正規化デバイス座標（NDC）でのずれ。
    struct RasterSampleJitter
    {
        float PixelX = 0.0f;
        float PixelY = 0.0f;
        float NdcX = 0.0f;
        float NdcY = 0.0f;
    };

    /// 出力フレームごとに最後の 2K 刻みをシャッター区間とし、等分した各区間の中央で撮る。
    class RasterAccumulationPlan
    {
    public:
        /// シャッターの秒数を分子と分母で指定する。失敗時は outPlan を変えず、outError があれば理由を返す。
        [[nodiscard]] static bool TryCreate(uint32_t frameRate, uint32_t sampleCount,
                                            int64_t shutterNumerator, int64_t shutterDenominator,
                                            RasterAccumulationPlan& outPlan, Container::String* outError = nullptr);

        [[nodiscard]] uint32_t GetFrameRate() const { return m_FrameRate; }
        [[nodiscard]] uint32_t GetSampleCount() const { return m_SampleCount; }
        [[nodiscard]] uint32_t GetStepsPerFrame() const { return m_StepsPerFrame; }
        [[nodiscard]] uint32_t GetStepsPerSecond() const { return m_FrameRate * m_StepsPerFrame; }

        /// 刻みは 1 から N まで。最後の試料は N−1 で撮り、N で受け取る。
        [[nodiscard]] uint32_t GetFirstSampleStep() const { return m_StepsPerFrame - 2 * m_SampleCount + 1; }
        [[nodiscard]] uint32_t GetLastSampleStep() const { return m_StepsPerFrame > 0 ? m_StepsPerFrame - 1 : 0; }
        /// 撮る刻みのときだけ、0 から K−1 までの試料番号を返す。
        [[nodiscard]] bool TryGetSampleIndex(uint32_t step, uint32_t& outSampleIndex) const;

        /// frame は −1 以上。カット直後は bFreezeShutter を指定すると区間内の全時刻がフレームの時刻になる。
        /// ちょうど半分の tick はゼロから遠い側に丸め、表せる上限を超えた時刻は上限にそろえる。
        [[nodiscard]] TimelineTick GetStepTick(int64_t frame, uint32_t step, bool bFreezeShutter = false) const;
        /// 試料番号は 0 から数える。寸法が 0 の軸では NDC のずれを 0 にする。
        [[nodiscard]] RasterSampleJitter GetJitter(uint32_t sampleIndex, uint32_t width, uint32_t height) const;

    private:
        uint32_t m_FrameRate = 0;
        uint32_t m_SampleCount = 0;
        uint32_t m_StepsPerFrame = 0;
    };

    /// 画像 1 枚分の合計を保持し、指定した枚数の RGBA 画像を成分ごとに平均する。
    class RasterFrameAccumulator
    {
    public:
        [[nodiscard]] bool Initialize(uint32_t width, uint32_t height, uint32_t sampleCount);
        /// 確保した領域を次の出力フレームに使い回す。
        void Reset();
        /// 寸法や成分数が違う画像は加えない。枚数を超えると Reset まで平均を取り出せない。
        [[nodiscard]] bool AddSample(uint32_t width, uint32_t height, const Container::VariableArray<float>& pixels);
        /// 指定した枚数がそろったときだけ outPixels を更新する。
        [[nodiscard]] bool TryGetAverage(Container::VariableArray<float>& outPixels) const;

    private:
        uint32_t m_Width = 0;
        uint32_t m_Height = 0;
        uint32_t m_SampleCount = 0;
        uint32_t m_AddedCount = 0;
        Container::VariableArray<double> m_Sum;
    };
} // namespace NorvesLib::Modules::Cinematic
