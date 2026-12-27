#pragma once

#include "Container/Containers.h"
#include "Rendering/RenderGraph/RenderGraphTypes.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphDump.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::RHI
{
    class TransientResourcePool;
}

namespace NorvesLib::Core::Rendering
{
    struct ViewRenderContext;

    struct RGTextureOutput
    {
        Identity Name;
        RGTextureHandle Handle;
        RHI::TexturePtr Texture;
    };

    struct RenderGraphExecutionResult
    {
        bool bSuccess = false;
        uint32_t ExecutedPassCount = 0;
        Container::UnorderedMap<Identity, RGTextureOutput, Identity::Hasher> TextureOutputs;

        bool TryGetTexture(Identity name, RHI::TexturePtr& outTexture) const
        {
            outTexture = nullptr;
            if (!name.IsValid())
            {
                return false;
            }

            auto it = TextureOutputs.find(name);
            if (it == TextureOutputs.end() || !it->second.Texture)
            {
                return false;
            }

            outTexture = it->second.Texture;
            return true;
        }
    };

    class RenderGraph
    {
    public:
        RenderGraph() = default;
        ~RenderGraph();

        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;

        bool Initialize(RHI::TransientResourcePool* transientPool);
        void Shutdown();
        bool IsInitialized() const
        {
            return m_bInitialized;
        }

        void BeginFrame(uint64_t frameIndex);
        void Reset();

        uint32_t AddPass(IRenderGraphPass* pass);
        bool AddDependency(uint32_t beforePassIndex, uint32_t afterPassIndex);

        bool Compile();
        bool Compile(const ViewRenderContext& context);
        bool Execute(ViewRenderContext& context);
        RenderGraphExecutionResult ExecuteWithResult(ViewRenderContext& context);

        void SetDebugDumpOptions(const RGDumpOptions& options);
        const RGDumpOptions& GetDebugDumpOptions() const
        {
            return m_DebugDumpOptions;
        }
        RGDumpStrings BuildDebugDump() const;
        RGDumpStrings BuildDebugDump(const RGDumpOptions &options) const;
        bool IsDebugDumpSupported() const;
        bool WriteDebugDumpFiles();

        const RenderGraphExecutionResult& GetLastExecutionResult() const
        {
            return m_LastExecutionResult;
        }

        bool TryGetLastOutputTexture(Identity name, RHI::TexturePtr& outTexture) const
        {
            return m_LastExecutionResult.TryGetTexture(name, outTexture);
        }

        const Container::VariableArray<uint32_t>& GetCompiledPassOrder() const
        {
            return m_CompiledPassOrder;
        }

        const Container::VariableArray<RGCompiledBarrier>& GetCompiledBarriers() const
        {
            return m_CompiledBarriers;
        }

        const Container::VariableArray<RGCompiledResourceLifetime>& GetCompiledResourceLifetimes() const
        {
            return m_CompiledResourceLifetimes;
        }

        const Container::VariableArray<RGTransientAllocationStep>& GetTransientAllocationPlan() const
        {
            return m_TransientAllocationPlan;
        }

        // 直近の Execute が記録の前に決めたバリアの layout（GetCompiledBarriers() と同じ並び）
        const Container::VariableArray<RGPlannedBarrier>& GetPlannedBarriers() const
        {
            return m_PlannedBarriers;
        }

        const Container::VariableArray<RGRecordSegment>& GetRecordSegments() const
        {
            return m_RecordSegments;
        }

        // 記録のリストの区間（コンパイルした順。Serial だけのグラフは 1 つ）
        const Container::VariableArray<RGRecordListSegment>& GetRecordListSegments() const
        {
            return m_RecordListSegments;
        }

        // 直近の Execute が RecordListSource から受け取ったリストの数
        uint32_t GetLastAcquiredRecordListCount() const
        {
            return m_LastAcquiredRecordListCount;
        }

        bool TryGetCompiledResourceLifetime(RGResourceHandle handle, RGCompiledResourceLifetime& outLifetime) const;
        bool TryGetDeclaredPassVersionDiagnostic(uint32_t passIndex,
                                                 uint32_t accessIndex,
                                                 RGNamedResourceVersionDiagnostic& outDiagnostic) const;
        RenderGraphDebugStats GetDebugStats() const
        {
            RenderGraphDebugStats stats;
            stats.DeclaredPassCount = static_cast<uint32_t>(m_Passes.size());
            stats.CompiledPassCount = static_cast<uint32_t>(m_CompiledPassOrder.size());
            stats.ExecutedPassCount = m_LastExecutedPassCount;
            stats.TransientAcquireCount = m_LastTransientAcquireCount;
            stats.BarrierCount = m_LastCompiledBarrierCount;
            return stats;
        }

        uint32_t GetDeclaredPassAccessCount(uint32_t passIndex) const;
        bool TryGetNamedResourceVersion(Identity name, uint32_t& outVersion) const;
        bool TryGetDeclaredPassAccess(uint32_t passIndex,
                                      uint32_t accessIndex,
                                      RGResourceHandle& outResource,
                                      RGAccessMode& outMode,
                                      RHI::ResourceState& outState,
                                      RHI::ResourceState& outFinalState,
                                      bool* outColorAttachmentLoadStore = nullptr,
                                      RHI::AttachmentLoadOp* outLoadOp = nullptr,
                                      RHI::AttachmentStoreOp* outStoreOp = nullptr,
                                      RGAttachmentKind* outAttachmentKind = nullptr,
                                      RGAttachmentMutability* outAttachmentMutability = nullptr) const;

        uint32_t GetPassCount() const
        {
            return static_cast<uint32_t>(m_Passes.size());
        }

        uint32_t GetLastExecutedPassCount() const
        {
            return m_LastExecutedPassCount;
        }

        uint32_t GetLastCompiledBarrierCount() const
        {
            return m_LastCompiledBarrierCount;
        }

        uint32_t GetLastTransientAcquireCount() const
        {
            return m_LastTransientAcquireCount;
        }

        // 名前がテクスチャとして公開されているか（読むだけ）。無い名前・バッファ・無効な Identity は false で、
        // TryReadTexture・TryGetTexture と違いグラフのエラーにせずログも出さない。
        // 対象は最後の Reset・Compile の後に宣言された名前（Compile の最初に名前の表を消す）。
        // Declare の中で呼べば、それより前に宣言したパスが公開した名前だけが見える。
        bool HasNamedTexture(Identity name) const
        {
            if (!name.IsValid())
            {
                return false;
            }
            const auto it = m_NamedResources.find(name);
            return it != m_NamedResources.end() && it->second.Kind == RGResourceKind::Texture;
        }

        // テクスチャとして公開された名前を順不同で visitor(const Identity&) に渡す（読むだけ）。
        // 対象は HasNamedTexture と同じく、最後の Reset・Compile の後に宣言された名前。
        template <typename TVisitor>
        void ForEachNamedTexture(TVisitor&& visitor) const
        {
            for (const auto& entry : m_NamedResources)
            {
                if (entry.second.Kind == RGResourceKind::Texture)
                {
                    visitor(entry.first);
                }
            }
        }

#if NORVES_ENABLE_STATS
        // passIndex より前に宣言したパスが公開したテクスチャ名を順不同で visitor(const Identity&) に渡す（読むだけ）。
        // パスを登録しないフレームに、その差し込み位置で読める名前をコンパイル後に調べるために使う。
        template <typename TVisitor>
        void ForEachNamedTexturePublishedBefore(uint32_t passIndex, TVisitor&& visitor) const
        {
            for (const auto& entry : m_NamedResources)
            {
                if (entry.second.Kind == RGResourceKind::Texture && entry.second.PublishedPassIndex < passIndex)
                {
                    visitor(entry.first);
                }
            }
        }
#endif

    private:
        friend class RenderGraphBuilder;
        friend class RenderGraphResources;

        struct RGResourceRecord
        {
            RGResourceHandle Handle;
            RGResourceKind Kind = RGResourceKind::Invalid;
            RGResourceLifetime Lifetime = RGResourceLifetime::Invalid;
            RGTextureDesc TextureDesc;
            RGBufferDesc BufferDesc;
            RHI::TexturePtr ImportedTexture;
            RHI::BufferPtr ImportedBuffer;
            RHI::TexturePtr ExecutionTexture;
            RHI::BufferPtr ExecutionBuffer;
            RHI::ResourceState InitialState = RHI::ResourceState::Undefined;
            const char* DebugName = nullptr;
        };

        struct RGPassAccess
        {
            RGResourceHandle Resource;
            RGAccessMode Mode = RGAccessMode::Read;
            RHI::ResourceState State = RHI::ResourceState::ShaderResource;
            RHI::ResourceState FinalState = RHI::ResourceState::ShaderResource;
            bool bAttachment = false;
            RGAttachmentKind AttachmentKind = RGAttachmentKind::Color;
            RGAttachmentMutability AttachmentMutability = RGAttachmentMutability::Write;
            RHI::AttachmentLoadOp LoadOp = RHI::AttachmentLoadOp::DontCare;
            RHI::AttachmentStoreOp StoreOp = RHI::AttachmentStoreOp::Store;
            uint64_t BufferOffset = 0;
            uint64_t BufferSize = 0;
            Identity NamedResourceIdentity;
            bool bNamedResourceVersionBeforeValid = false;
            uint32_t NamedResourceVersionBefore = 0;
            bool bNamedResourceVersionAfterValid = false;
            uint32_t NamedResourceVersionAfter = 0;
            bool bCreatesNewHead = false;
            bool bMutatesCurrentHead = false;
        };

        struct RGPassDeclaration
        {
            Container::VariableArray<RGPassAccess> Accesses;
            bool bPreserveInsertionOrder = false;
        };

        struct RGPassDependency
        {
            uint32_t BeforePassIndex = RGInvalidPassIndex;
            uint32_t AfterPassIndex = RGInvalidPassIndex;
        };

        struct RGNamedResource
        {
            RGResourceKind Kind = RGResourceKind::Invalid;
            RGResourceHandle CurrentHead;
            uint32_t Version = 0;
#if NORVES_ENABLE_STATS
            // この名前を初めて公開し、名前の表に追加したパスの番号。
            uint32_t PublishedPassIndex = RGInvalidPassIndex;
#endif
        };

        RGResourceHandle CreateTextureResource(const RGTextureDesc& desc);
        RGResourceHandle CreateBufferResource(const RGBufferDesc& desc);
        RGResourceHandle CreateLogicalResource(const char* debugName);
        RGResourceHandle ImportTextureResource(RHI::TexturePtr texture,
                                               RHI::ResourceState initialState,
                                               const char* debugName);
        RGResourceHandle ImportBufferResource(RHI::BufferPtr buffer,
                                              RHI::ResourceState initialState,
                                              const char* debugName);

        RGTextureHandle CreateTextureResourceHandle(const RGTextureDesc& desc);
        RGBufferHandle CreateBufferResourceHandle(const RGBufferDesc& desc);
        bool PublishTextureResource(Identity name, RGTextureHandle handle);
        bool PublishTextureResource(Identity name, RGResourceHandle handle);
        bool PublishBufferResource(Identity name, RGBufferHandle handle);
        RGTextureHandle ReadTextureResource(uint32_t passIndex,
                                            Identity name,
                                            RHI::ResourceState state);
        bool TryReadTextureResource(uint32_t passIndex,
                                    Identity name,
                                    RGTextureHandle& outHandle,
                                    RHI::ResourceState state);
        bool TryLoadStoreColorAttachmentResource(uint32_t passIndex,
                                                 Identity name,
                                                 RGTextureHandle& outHandle,
                                                 RHI::AttachmentLoadOp loadOp,
                                                 RHI::AttachmentStoreOp storeOp,
                                                 RHI::ResourceState state,
                                                 RHI::ResourceState finalState);
        bool TryUseAttachmentResource(uint32_t passIndex,
                                      Identity name,
                                      RGTextureHandle& outHandle,
                                      RGAttachmentKind kind,
                                      RGAttachmentMutability mutability,
                                      RHI::AttachmentLoadOp loadOp,
                                      RHI::AttachmentStoreOp storeOp,
                                      RHI::ResourceState state,
                                      RHI::ResourceState finalState);
        RGBufferHandle ReadBufferResource(uint32_t passIndex,
                                          Identity name,
                                          RHI::ResourceState state,
                                          uint64_t offset = 0,
                                          uint64_t size = 0);
        RGTextureHandle WriteTextureResource(uint32_t passIndex,
                                             Identity name,
                                             const RGTextureDesc& desc,
                                             RHI::ResourceState state,
                                             RHI::ResourceState finalState);
        RGTextureHandle WriteTextureAttachmentResource(uint32_t passIndex,
                                                       Identity name,
                                                       const RGTextureDesc& desc,
                                                       RGAttachmentKind kind,
                                                       RHI::AttachmentLoadOp loadOp,
                                                       RHI::AttachmentStoreOp storeOp,
                                                       RHI::ResourceState state,
                                                       RHI::ResourceState finalState);
        RGBufferHandle WriteBufferResource(uint32_t passIndex,
                                           Identity name,
                                           const RGBufferDesc& desc,
                                           RHI::ResourceState state,
                                           RHI::ResourceState finalState,
                                           uint64_t offset = 0,
                                           uint64_t size = 0);
        bool TryGetTextureResource(Identity name, RGTextureHandle& outHandle);
        bool TryGetBufferResource(Identity name, RGBufferHandle& outHandle);
        bool HasNamedBufferResource(Identity name) const;
        bool ExportTextureResource(Identity name, RGTextureHandle handle);
        bool ExportTextureResource(Identity name, RGResourceHandle handle);

        void AddAccess(uint32_t passIndex,
                       RGResourceHandle handle,
                       RGAccessMode mode,
                       RHI::ResourceState state,
                       RHI::ResourceState finalState,
                       Identity namedResourceIdentity = Identity{},
                       uint64_t bufferOffset = 0,
                       uint64_t bufferSize = 0);
        void AddAttachmentAccess(uint32_t passIndex,
                                 RGResourceHandle handle,
                                 RGAttachmentKind kind,
                                 RGAttachmentMutability mutability,
                                 RHI::AttachmentLoadOp loadOp,
                                 RHI::AttachmentStoreOp storeOp,
                                 RHI::ResourceState state,
                                 RHI::ResourceState finalState,
                                 Identity namedResourceIdentity = Identity{});
        void AddPreserveInsertionOrder(uint32_t passIndex);
        bool NormalizeBufferRange(RGResourceHandle handle,
                                  uint64_t offset,
                                  uint64_t size,
                                  uint64_t& outOffset,
                                  uint64_t& outSize) const;

        bool CompileInternal(const ViewRenderContext* context);
        bool ValidatePassAccesses() const;
        bool ValidatePassIndex(uint32_t passIndex) const;
        bool ValidateHandle(RGResourceHandle handle) const;
        bool ValidateTextureHandle(RGTextureHandle handle) const;
        bool ValidateBufferHandle(RGBufferHandle handle) const;
        bool ValidateNamedResource(Identity name, RGResourceKind expectedKind, const RGNamedResource*& outResource) const;
        void MarkGraphError();
        bool AddEdge(uint32_t beforePassIndex,
                     uint32_t afterPassIndex,
                     Container::VariableArray<Container::VariableArray<uint32_t>>& adjacency,
                     Container::VariableArray<uint32_t>& indegree) const;
        bool BuildDependencyGraph(Container::VariableArray<Container::VariableArray<uint32_t>>& adjacency,
                                  Container::VariableArray<uint32_t>& indegree) const;
        bool TopologicalSort(const Container::VariableArray<Container::VariableArray<uint32_t>>& adjacency,
                             Container::VariableArray<uint32_t> indegree);
        void BuildResourceLifetimes();
        bool ValidateResourceLifetimes() const;
        void BuildTransientAllocationPlan();
        void BuildBarriers();
        bool ShouldBuildDebugDump() const;
        bool ShouldWriteDebugDump() const;
        bool ShouldEmitDebugMarkers() const;

        bool AcquireTransientResourcesForOrderIndex(uint32_t orderIndex);
        bool AcquireTransientResource(RGResourceRecord& resource);
        void BuildRecordSegments();
        void BuildRecordListSegments();
        bool IsParallelRecordPass(uint32_t passIndex) const;
        // orderIndex のパスが、[firstOrderIndex, orderIndex) のどれかのパスの記録の結果を読むか（同時に記録する並びの切れ目）
        bool ReadsRecordingInRange(uint32_t firstOrderIndex, uint32_t orderIndex) const;
        bool RecordSerialPass(uint32_t orderIndex,
                              const RGRecordSegment& segment,
                              RenderGraphResources& resources,
                              ViewRenderContext& context,
                              uint32_t& nextBarrierIndex,
                              bool& bFlushedInSerialSegment);
        bool RecordParallelPasses(uint32_t firstOrderIndex,
                                  uint32_t endOrderIndex,
                                  const RGRecordSegment& segment,
                                  RenderGraphResources& resources,
                                  ViewRenderContext& context,
                                  uint32_t& nextBarrierIndex,
                                  bool& bFlushedInSerialSegment,
                                  Container::VariableArray<RHI::ICommandList*>& segmentLists);
        // traceRecordMs があれば、RG.Record.<パス> の区間を書き込む費用をそこへ足し込む（RenderThread の Serial の記録だけ）
        void RecordPassExecute(uint32_t passIndex,
                               RenderGraphResources& resources,
                               ViewRenderContext& context,
                               float* traceRecordMs = nullptr);
        bool PlanRecording(ViewRenderContext& context);
        void PlanSegmentLayouts(const RGRecordSegment& segment);
        void PlanBarrierLayouts(uint32_t barrierIndex);
        void PlanPassFinalLayouts(uint32_t passIndex);
        void PlanPassSampledLayouts(uint32_t orderIndex);
        bool CommitSampledLayouts(uint32_t firstOrderIndex, uint32_t endOrderIndex, ViewRenderContext& context);
        void CommitPlannedLayouts(ViewRenderContext& context);
        void ConfirmRecordedLayouts(const RGRecordSegment& segment, ViewRenderContext& context);
        void ConfirmAllTextureLayouts(ViewRenderContext& context);
        RHI::ITexture* GetPlannedTexture(uint32_t resourceIndex) const;
        bool ExecuteBarrier(uint32_t barrierIndex, ViewRenderContext& context);
        /** @brief 保留のフレームコマンドを流す。流したコマンドがあれば true。 */
        bool FlushPendingFrameCommands(ViewRenderContext& context) const;

        RHI::TexturePtr ResolveTexture(RGResourceHandle handle);
        RHI::BufferPtr ResolveBuffer(RGResourceHandle handle);
        RHI::ITexture* ResolveTextureRaw(RGResourceHandle handle);
        RHI::IBuffer* ResolveBufferRaw(RGResourceHandle handle);
        RHI::TexturePtr ResolveTexture(RGTextureHandle handle);
        RHI::BufferPtr ResolveBuffer(RGBufferHandle handle);
        RHI::ITexture* ResolveTextureRaw(RGTextureHandle handle);
        RHI::IBuffer* ResolveBufferRaw(RGBufferHandle handle);

        void ClearCompileData();
        void ClearCompiledProducts();
        bool HasResourceUsage(RHI::ResourceUsage usage, RHI::ResourceUsage flag) const;

        RHI::TransientResourcePool* m_TransientPool = nullptr;
        Container::VariableArray<IRenderGraphPass*> m_Passes;
        Container::VariableArray<RGResourceRecord> m_Resources;
        Container::VariableArray<RGPassDeclaration> m_PassDeclarations;
        Container::VariableArray<RGPassDependency> m_ExplicitDependencies;
        Container::VariableArray<uint32_t> m_CompiledPassOrder;
        Container::VariableArray<RGCompiledBarrier> m_CompiledBarriers;
        Container::VariableArray<RGCompiledResourceLifetime> m_CompiledResourceLifetimes;
        Container::VariableArray<RGTransientAllocationStep> m_TransientAllocationPlan;
        Container::VariableArray<RGRecordSegment> m_RecordSegments;
        Container::VariableArray<RGRecordListSegment> m_RecordListSegments;
        // コンパイルした順ごとの、Parallel で記録するかの印
        Container::VariableArray<uint8_t> m_ParallelRecordOrders;
        // パスの登録時の名前から作った、記録の区間の名前（RG.Record.<パス>。パスの番号の順。計測が無効なら空）
        Container::VariableArray<Container::String> m_PassRecordScopeNames;
        Container::VariableArray<RGPlannedBarrier> m_PlannedBarriers;
        // 資源ごとの計画上の共有の layout と、書き戻しが要るかの印（Texture だけ使う）
        Container::VariableArray<RHI::TextureLayout> m_PlannedTextureLayouts;
        Container::VariableArray<uint8_t> m_PlannedTextureLayoutDirty;
        // 計画した区間で、パスがサンプルする Texture のパスの中の layout（バリアの後）。記述子の書き込みは共有の
        // layout が General かどうかで image の layout を決めるので、記録の前にこの値を書き戻す。
        // 今の区間の分だけ持ち、コンパイルした順ごとに [Begin, End) の範囲を指す。
        struct RGSampledTextureLayout
        {
            uint32_t ResourceIndex = 0;
            RHI::TextureLayout Layout = RHI::TextureLayout::Undefined;
        };
        Container::VariableArray<RGSampledTextureLayout> m_PlannedSampledLayouts;
        Container::VariableArray<uint32_t> m_PlannedSampledBegins;
        Container::VariableArray<uint32_t> m_PlannedSampledEnds;
        bool m_bLoggedSampledLayoutConflict = false;
        // 直近に出した、Parallel で記録するパスの組
        Container::String m_LastLoggedParallelPasses;
        Container::UnorderedMap<Identity, RGNamedResource, Identity::Hasher> m_NamedResources;
#if NORVES_ENABLE_STATS
        // コンパイル中に Declare を呼んでいるパスの番号。それ以外は無効。
        uint32_t m_DeclaringPassIndex = RGInvalidPassIndex;
#endif
        Container::UnorderedMap<Identity, RGTextureHandle, Identity::Hasher> m_TextureExports;
        RenderGraphExecutionResult m_LastExecutionResult;
        uint32_t m_HandleGeneration = 1;
        uint32_t m_CrashGraphOrdinal = 0;
        uint32_t m_LastExecutedPassCount = 0;
        uint64_t m_FrameIndex = 0;
        RGDumpOptions m_DebugDumpOptions;
        uint32_t m_DebugDumpFrameCount = 0;
        uint32_t m_LastCompiledBarrierCount = 0;
        uint32_t m_LastTransientAcquireCount = 0;
        uint32_t m_LastAcquiredRecordListCount = 0;
        // 1 回の Execute で何度も通る短い区間の合計（記録の件数を増やさないよう足し込み、Execute の終わりに 1 件ずつ記録する）。
        // RG.SegmentBegin・RG.SegmentEnd は区間の頭と終わり、RG.Barriers はパスの前、RG.FlushPending はパスの後、
        // RG.TraceRecord は Serial のパスの RG.Record.* の区間をトレースへ書き込む費用（計測そのものの費用）。
        float m_SegmentBeginMs = 0.0f;
        float m_SegmentEndMs = 0.0f;
        float m_PassBarriersMs = 0.0f;
        float m_PassFlushPendingMs = 0.0f;
        float m_TraceRecordMs = 0.0f;
        bool m_bExecuteStageTiming = false;
        bool m_bInitialized = false;
        bool m_bCompiled = false;
        bool m_bHasGraphError = false;
    };

} // namespace NorvesLib::Core::Rendering
