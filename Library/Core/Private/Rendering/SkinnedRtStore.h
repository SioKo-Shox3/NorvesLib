#pragma once

#include "Container/Containers.h"
#include "Debug/DebugConfig.h"
#include "Rendering/FramePacket.h"
#include "Rendering/SkinningComputePass.h"

namespace NorvesLib::Core::Rendering
{
    class ShaderManager;
    class SkinnedMeshResources;

    /** @brief BLAS の構築設定。既定では毎回作り直す */
    struct SkinnedRtBlasSettings
    {
        bool bRefit = false;
        // 同じ BLAS の使用回数で数える。0 と 1 は毎回作り直す。
        uint32_t RebuildIntervalFrames = 8;
    };

    /** @brief 記録に使うサービスと、飛行中の枠およびパケットのスロット */
    struct SkinnedRtFrameContext
    {
        RHI::IDevice* Device = nullptr;
        ShaderManager* Shaders = nullptr;
        SkinnedMeshResources* SkinnedMeshes = nullptr;
        uint32_t InFlightFrameIndex = 0;
        uint32_t FrameSlot = 0;
        SkinnedRtBlasSettings Settings;
    };

    /** @brief サブメッシュ 1 件。コンポーネントの姿勢は同じフレーム内の全要求で共通 */
    struct SkinnedRtDrawRequest
    {
        Container::TSharedPtr<const SkinnedMeshFrameLease> FrameLease;
        const Container::VariableArray<Math::Matrix4x4>* BonePalette = nullptr;
        const Math::Matrix4x4* WorldTransform = nullptr;
        uint64_t ComponentId = 0;
        uint32_t IndexOffset = 0;
        uint32_t IndexCount = 0;
        bool bOpaque = true;
    };

    /** @brief 記録した BLAS と、シェーダーがアドレスで読む入力バッファ */
    struct SkinnedRtDrawResult
    {
        RHI::AccelerationStructurePtr BottomLevel;
        RHI::BufferPtr VertexBuffer;
        // インデックスは変形済み頂点バッファの先頭を基準とする。
        RHI::BufferPtr IndexBuffer;
        uint32_t VertexCount = 0;
        uint32_t VertexStride = 0;
    };

#if NORVES_ENABLE_STATS
    /** @brief このフレームの記録結果。BLAS の件数は提出の確定時に加える */
    struct SkinnedRtFrameStats
    {
        uint32_t SkinnedComponents = 0;
        uint32_t RebuiltBlases = 0;
        uint32_t RefittedBlases = 0;
        // コンポーネントの準備失敗は一度、要求の不備と BLAS の失敗は要求ごとに数える。
        uint32_t Failures = 0;
    };
#endif

    /** @brief RenderThread でスキンの変形と RT 用 BLAS の構築を記録する */
    class SkinnedRtStore final
    {
    public:
        /** @brief 飛行中の枠の完了後に呼ぶ。false のフレームではスキンを記録できない */
        bool BeginFrame(const SkinnedRtFrameContext& context);
        /** @brief 変形と BLAS を記録する。コマンドリストは記録順に同じグラフィックスキューへ提出する */
        bool RecordDraw(RHI::ICommandList& commandList,
                        const SkinnedRtDrawRequest& request,
                        SkinnedRtDrawResult& outResult);
        /** @brief 記録を閉じ、このフレームに使わなかった項目を手放す */
        void EndFrame();
        /** @brief 提出できた記録を確定する。EndFrame の前後どちらでも呼べる */
        void CommitRecordedFrame();
        /** @brief 提出に届かなかった記録を取り消す。EndFrame の前後どちらでも呼べる */
        void AbortRecordedFrame();
        /** @brief 未確定の記録を取り消し、コンポーネントとインデックスの項目を手放す */
        void ReleaseEntries();
        /** @brief デバイスを手放す前に資源を解放する */
        void Shutdown();
#if NORVES_ENABLE_STATS
        /** @brief 次の BeginFrame までこのフレームの数を返す */
        [[nodiscard]] const SkinnedRtFrameStats& GetFrameStats() const { return m_Stats; }
#endif

    private:
        enum class PendingBuild : uint8_t
        {
            None,
            Build,
            Update
        };

        struct BlasEntry
        {
            RHI::AccelerationStructurePtr Structure;
            uint32_t RefitsSinceBuild = 0;
            bool bHasCommittedBuild = false;
            PendingBuild Pending = PendingBuild::None;
        };

        struct Slot
        {
            RHI::BufferPtr Vertices;
            // 上位 32 ビットが IndexOffset、下位 32 ビットが IndexCount。
            Container::UnorderedMap<uint64_t, Container::TSharedPtr<BlasEntry>> Blases;
        };

        struct ComponentEntry
        {
            SkinnedMeshHandle MeshHandle;
            Container::TWeakPtr<const SkinnedMeshAssetLease> AssetLease;
            Slot Slots[FRAME_PACKET_BUFFER_COUNT];
            RHI::BufferPtr DiscardVertices;
            RHI::BufferPtr FrameIndices;
            uint64_t LastUsedFrame = 0;
        };

        struct IndexEntry
        {
            Container::TWeakPtr<const SkinnedMeshAssetLease> AssetLease;
            RHI::BufferPtr Buffer;
            uint64_t LastUsedFrame = 0;
            bool bCopyPending = false;
        };

        RHI::BufferPtr PrepareComponent(RHI::ICommandList& commandList,
                                         const SkinnedRtDrawRequest& request,
                                         uint32_t vertexCount,
                                         ComponentEntry& component,
                                         Slot& slot);
        RHI::BufferPtr ResolveIndexBuffer(RHI::ICommandList& commandList,
                                          const Container::TSharedPtr<const SkinnedMeshAssetLease>& asset,
                                          const SkinnedMeshPreparedDraw& prepared);
        RHI::AccelerationStructurePtr RecordBlas(RHI::ICommandList& commandList,
                                                 const SkinnedRtDrawRequest& request,
                                                 uint32_t vertexCount,
                                                 const RHI::BufferPtr& indices,
                                                 Slot& slot);

        SkinningCompute m_Skinning;
        Container::UnorderedMap<uint64_t, ComponentEntry> m_Components;
        Container::Map<SkinnedMeshHandle, IndexEntry> m_Indices;
        Container::VariableArray<Container::TSharedPtr<BlasEntry>> m_PendingBlases;
        Container::VariableArray<RHI::BufferPtr> m_IndexCopySources[FrameUseRingMaxInFlightSlots];
        SkinnedRtFrameContext m_Context;
#if NORVES_ENABLE_STATS
        SkinnedRtFrameStats m_Stats;
#endif
        RHI::IDevice* m_Device = nullptr;
        uint64_t m_FrameSerial = 0;
        bool m_bInitializeAttempted = false;
        bool m_bFrameBegun = false;
        bool m_bRecording = false;
        bool m_bReuseBarrierRecorded = false;
    };
} // namespace NorvesLib::Core::Rendering
