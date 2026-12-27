#pragma once

#include "IGPUResourceAllocator.h"
#include "Container/Containers.h"
#include <cstdint>

namespace NorvesLib::RHI
{

    /**
     * @brief レンダーターゲットキー（プール検索用）
     */
    struct RenderTargetKey
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Depth = 1;
        uint32_t MipLevels = 1;
        uint32_t ArraySize = 1;
        TextureDimension Dimension = TextureDimension::Texture2D;
        bool IsCubemap = false;
        Format Format = Format::UNKNOWN;
        ResourceUsage Usage = ResourceUsage::None;

        bool operator==(const RenderTargetKey& other) const
        {
            return Width == other.Width &&
                   Height == other.Height &&
                   Depth == other.Depth &&
                   MipLevels == other.MipLevels &&
                   ArraySize == other.ArraySize &&
                   Dimension == other.Dimension &&
                   IsCubemap == other.IsCubemap &&
                   Format == other.Format &&
                   Usage == other.Usage;
        }

        bool operator<(const RenderTargetKey& other) const
        {
            if (Width != other.Width)
            {
                return Width < other.Width;
            }
            if (Height != other.Height)
            {
                return Height < other.Height;
            }
            if (Depth != other.Depth)
            {
                return Depth < other.Depth;
            }
            if (MipLevels != other.MipLevels)
            {
                return MipLevels < other.MipLevels;
            }
            if (ArraySize != other.ArraySize)
            {
                return ArraySize < other.ArraySize;
            }
            if (Dimension != other.Dimension)
            {
                return static_cast<int>(Dimension) < static_cast<int>(other.Dimension);
            }
            if (IsCubemap != other.IsCubemap)
            {
                return IsCubemap < other.IsCubemap;
            }
            if (Format != other.Format)
            {
                return static_cast<int>(Format) < static_cast<int>(other.Format);
            }
            return static_cast<uint32_t>(Usage) < static_cast<uint32_t>(other.Usage);
        }
    };

    /**
     * @brief バッファキー（プール検索用）
     */
    struct BufferKey
    {
        uint64_t Size = 0;
        ResourceUsage Usage = ResourceUsage::None;
        bool CPUAccessible = false;

        bool operator==(const BufferKey& other) const
        {
            return Size == other.Size &&
                   Usage == other.Usage &&
                   CPUAccessible == other.CPUAccessible;
        }

        bool operator<(const BufferKey& other) const
        {
            if (Size != other.Size) return Size < other.Size;
            if (Usage != other.Usage) return static_cast<uint32_t>(Usage) < static_cast<uint32_t>(other.Usage);
            return CPUAccessible < other.CPUAccessible;
        }
    };

    /**
     * @brief フレーム内一時リソースのプール
     *
     * レンダーターゲット、中間バッファなど
     * フレーム内で再利用可能なリソースを管理します。
     *
     * 責務:
     * - 一時リソースのプール管理
     * - サイズ/フォーマット別のリソース再利用
     * - フレーム終了時のリソース返却
     * - 将来のResourceProducerの基盤
     *
     * 使用例:
     * ```cpp
     * pool->BeginFrame(frameIndex);
     * 
     * auto* rt = pool->AcquireRenderTarget(1920, 1080, Format::R8G8B8A8_UNORM, "GBuffer_Albedo");
     * // レンダリング...
     * 
     * pool->EndFrame();  // 使用中リソースがプールに返却される
     * ```
     */
    class TransientResourcePool
    {
    public:
        /**
         * @brief コンストラクタ
         */
        TransientResourcePool() = default;

        /**
         * @brief デストラクタ
         */
        ~TransientResourcePool();

        /**
         * @brief 初期化します
         *
         * 一時の資源はスロットごとに分け、前に同じスロットで使った物だけを使い回す。スロットの数は
         * 飛行中のフレームの数と slotCount の大きい方。飛行中の数と同じならフレームの番号でスロットを引き、
         * 多ければ BeginFrame の回数で順に回す（開発ビルドの --rg-transient-slots で、描画先がフレームごとに
         * 替わる形を飛行中のフレームが 1 のままで作る）。
         * @param allocator GPUリソースアロケーター
         * @param framesInFlight 飛行中のフレームの数
         * @param slotCount スロットの数の下限（0 なら飛行中の数）
         * @return 初期化成功時true
         */
        bool Initialize(IGPUResourceAllocator* allocator, uint32_t framesInFlight = 2, uint32_t slotCount = 0);

        /** @brief スロットの数 */
        uint32_t GetSlotCount() const { return m_FramesInFlight; }

        /**
         * @brief 終了処理を行います
         */
        void Shutdown();

        // ========================================
        // フレーム管理
        // ========================================

        /**
         * @brief フレーム開始処理
         * @param frameIndex フレーム番号
         */
        void BeginFrame(uint64_t frameIndex);

        /**
         * @brief フレーム終了処理（使用中リソースを返却）
         */
        void EndFrame();

        // ========================================
        // レンダーターゲット
        // ========================================

        /**
         * @brief テクスチャを取得します（プールから再利用 or 新規作成）
         * @param desc テクスチャ記述子
         * @return テクスチャ
         */
        ITexture* AcquireTexture(const TextureDesc& desc);

        /** @brief テクスチャの所有権を共有する。アロケーターが所有権を渡さない場合は借用のみ。 */
        TexturePtr AcquireTextureShared(const TextureDesc& desc);

        /**
         * @brief レンダーターゲットを取得します（プールから再利用 or 新規作成）
         * @param width 幅
         * @param height 高さ
         * @param format フォーマット
         * @param debugName デバッグ用名前
         * @return レンダーターゲット
         */
        ITexture* AcquireRenderTarget(uint32_t width, uint32_t height, Format format, const char* debugName = nullptr);

        /**
         * @brief デプスステンシルバッファを取得します
         * @param width 幅
         * @param height 高さ
         * @param format フォーマット（デフォルトはD24_UNORM_S8_UINT）
         * @param debugName デバッグ用名前
         * @return デプスステンシルバッファ
         */
        ITexture* AcquireDepthStencil(uint32_t width, uint32_t height, 
                                       Format format = Format::D24_UNORM_S8_UINT, 
                                       const char* debugName = nullptr);

        // ========================================
        // バッファ
        // ========================================

        /**
         * @brief 一時バッファを取得します
         * @param size サイズ（バイト）
         * @param usage 使用用途
         * @param debugName デバッグ用名前
         * @return バッファ
         */
        IBuffer* AcquireBuffer(uint64_t size, ResourceUsage usage, const char* debugName = nullptr);

        /** @brief バッファの所有権を共有する。アロケーターが所有権を渡さない場合は借用のみ。 */
        BufferPtr AcquireBufferShared(uint64_t size, ResourceUsage usage, const char* debugName = nullptr);

        // ========================================
        // メモリ管理
        // ========================================

        /**
         * @brief 最大プールメモリを設定します
         * @param bytes 最大サイズ（バイト）
         */
        void SetMaxPoolMemory(size_t bytes) { m_MaxPoolMemory = bytes; }

        /**
         * @brief 余剰リソースを解放します
         */
        void Trim();

        /**
         * @brief 描画の寸法を段階的に変えた後、使わなくなった大きさの資源をプールから解放する。
         *
         * Trim は容量の上限（既定 256 MB）を超えた分を現在のスロットから解放するため、
         * 毎フレーム使う資源まで解放と再作成を繰り返すことがある。寸法の変更後は TrimUnused を使う。
         * @param unusedFrameCount 最後に使ってからの BeginFrame の最小回数。飛行中のフレームを
         *                         保護するため、スロット数に 1 を足した値を下限とする。
         * @return プールから解放したテクスチャとバッファの合計数
         */
        size_t TrimUnused(uint64_t unusedFrameCount);

        /**
         * @brief すべてのリソースを解放します
         */
        void ReleaseAll();

        // ========================================
        // 統計情報
        // ========================================

        /**
         * @brief プール内のレンダーターゲット数を取得します
         * @return レンダーターゲット数
         */
        size_t GetPooledRenderTargetCount() const;

        /**
         * @brief プール内のバッファ数を取得します
         * @return バッファ数
         */
        size_t GetPooledBufferCount() const;

        /**
         * @brief プールのメモリ使用量を取得します
         * @return メモリ使用量（バイト）
         */
        size_t GetPoolMemoryUsage() const;

    private:
        const TextureAllocation* AcquireTextureAllocation(const TextureDesc& desc);
        const BufferAllocation* AcquireBufferAllocation(uint64_t size, ResourceUsage usage, const char* debugName);

        /**
         * @brief プール内リソース情報
         */
        template<typename T>
        struct PooledResource
        {
            T* Resource = nullptr;
            TextureAllocation Texture;
            BufferAllocation Buffer;
            RenderTargetKey TextureKey;
            BufferKey BufferKeyValue;
            size_t Size = 0;
            uint32_t LastUsedFrameSlot = 0;
            uint64_t LastUsedSerial = 0;
        };

        IGPUResourceAllocator* m_Allocator = nullptr;
        // スロットの数（飛行中のフレームの数と指定の下限の大きい方）
        uint32_t m_FramesInFlight = 2;
        // スロットを BeginFrame の回数で回すか（スロットが飛行中の数より多いとき）
        bool m_bSlotBySerial = false;
        uint32_t m_CurrentFrameSlot = 0;
        uint64_t m_CurrentSerial = 0;
        size_t m_MaxPoolMemory = 256 * 1024 * 1024;  // 256MB

        // レンダーターゲットプール
        Core::Container::Map<RenderTargetKey, Core::Container::VariableArray<PooledResource<ITexture>>> m_RTPool;

        // バッファプール（サイズ別）
        Core::Container::Map<BufferKey, Core::Container::VariableArray<PooledResource<IBuffer>>> m_BufferPool;

        // 現在のフレームで使用中のリソース
        Core::Container::VariableArray<PooledResource<ITexture>> m_UsedRenderTargets;
        Core::Container::VariableArray<PooledResource<IBuffer>> m_UsedBuffers;

        // 初期化フラグ
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::RHI
