#include "Rendering/GridSimulation.h"
#include "Container/UnorderedSet.h"
#include "Logging/LogMacros.h"
#include "Rendering/GridSimulationPlan.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/ITexture.h"
#include <algorithm>
#include <cmath>
#include <exception>
#include <iterator>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        struct FormatInfo
        {
            RHI::Format Format;
            const char* WindowShader;
            const char* WindowShader3D;
            bool bExtended;
        };

        constexpr FormatInfo GridFormats[] = {
            {RHI::Format::R16_FLOAT, "GridSimulation/GridWindowR16F.comp", "GridSimulation/GridWindow3DR16F.comp", true},
            {RHI::Format::R16G16_FLOAT, "GridSimulation/GridWindowRG16F.comp", "GridSimulation/GridWindow3DRG16F.comp", true},
            {RHI::Format::R16G16B16A16_FLOAT, "GridSimulation/GridWindowRGBA16F.comp", "GridSimulation/GridWindow3DRGBA16F.comp", false},
            {RHI::Format::R32_FLOAT, "GridSimulation/GridWindowR32F.comp", "GridSimulation/GridWindow3DR32F.comp", false},
            {RHI::Format::R32G32B32A32_FLOAT, "GridSimulation/GridWindowRGBA32F.comp", "GridSimulation/GridWindow3DRGBA32F.comp", false}};
        static_assert(std::size(GridFormats) == static_cast<size_t>(GridSimulationFormat::RGBA32F) + 1u);

        RHI::ResourceState GetGridTextureState(const RHI::ICommandList& commands, const RHI::TexturePtr& texture)
        {
            switch (commands.GetTextureLayout(texture.get()))
            {
            case RHI::TextureLayout::ShaderReadOnly:
                return RHI::ResourceState::ShaderResource;
            case RHI::TextureLayout::General:
                return RHI::ResourceState::UnorderedAccess;
            case RHI::TextureLayout::TransferSource:
                return RHI::ResourceState::CopySource;
            case RHI::TextureLayout::TransferDest:
                return RHI::ResourceState::CopyDest;
            default:
                return RHI::ResourceState::Undefined;
            }
        }

        struct GridPipeline
        {
            RHI::ShaderPtr Shader;
            RHI::DescriptorSetLayoutPtr Layout;
            RHI::PipelinePtr Pipeline;

            bool Create(RHI::IDevice& device, ShaderManager& shaders, const Container::String& path,
                const GridSimulationStageDesc* stage)
            {
                RHI::DescriptorSetDesc layout;
                const auto add = [&](RHI::ResourceBindType type)
                {
                    const auto binding = static_cast<uint32_t>(layout.bindings.size());
                    layout.bindings.push_back({binding, type, RHI::ShaderStage::Compute});
                };
                if (stage)
                {
                    add(RHI::ResourceBindType::ConstantBuffer);
                    add(RHI::ResourceBindType::ConstantBuffer);
                    add(RHI::ResourceBindType::StructuredBuffer);
                    for (size_t i = 0; i < stage->Reads.size(); ++i)
                    {
                        add(RHI::ResourceBindType::CombinedImageSampler);
                    }
                    for (size_t i = 0; i < stage->Writes.size(); ++i)
                    {
                        add(RHI::ResourceBindType::RWTexture);
                    }
                }
                else
                {
                    add(RHI::ResourceBindType::RWTexture);
                    add(RHI::ResourceBindType::RWTexture);
                    add(RHI::ResourceBindType::ConstantBuffer);
                }

                Shader = shaders.LoadShader(path, RHI::ShaderStage::Compute);
                Layout = device.GetOrCreateDescriptorSetLayout(layout);
                if (!Shader || !Layout)
                {
                    return false;
                }
                RHI::ComputePipelineDesc desc;
                desc.computeShader = Shader;
                desc.descriptorSetLayouts.push_back(std::move(layout));
                Pipeline = device.CreateComputePipeline(desc);
                return static_cast<bool>(Pipeline);
            }
        };

        struct DomainResources
        {
            RHI::TexturePtr Textures[GridSimulationMaxGridsPerDomain][GridSimulationWorkBuffer + 1u];
            uint8_t WorkOwner[GridSimulationMaxGridsPerDomain] = {};
            GridPipeline Windows[2][std::size(GridFormats)];
            Container::VariableArray<GridPipeline> Stages;

            // 共有する作業画像とその状態は、最初の格子の番号で引く。
            uint8_t TextureGrid(GridSimulationBufferRef ref) const
            {
                return ref.Buffer == GridSimulationWorkBuffer ? WorkOwner[ref.Grid] : ref.Grid;
            }

            const RHI::TexturePtr& Texture(GridSimulationBufferRef ref) const
            {
                return Textures[TextureGrid(ref)][ref.Buffer];
            }
        };

        struct GridInfo
        {
            Identity Names[2]; // 公開名は常に「今」「前」の順。画像の入れ替えには連動させない。
            uint8_t BufferCount = 1u;
            float CellSizeMeters = 0.0f;
        };

        struct ImageOrigin
        {
            double X = 0.0;
            double Y = 0.0;
            double Z = 0.0;
            bool bValid = false;
        };

        // 宣言時の予測と記録済みの状態を分け、画像番号、原点、時計をまとめて確定する。
        struct DomainState
        {
            uint8_t CurrentBuffer[GridSimulationMaxGridsPerDomain] = {};
            ImageOrigin Origins[GridSimulationMaxGridsPerDomain][2];
            GridSimulationWindowOrigin Window;
            GridSimulationClockResult Clock;
            double SimulationSeconds = 0.0;
            double LastUpdateTime = 0.0;
            float StepSeconds = 0.0f;
        };

        bool IsMainView(const ViewRenderContext& context)
        {
            const auto* camera = context.GetActiveCamera();
            return camera && context.CommandList && std::isfinite(context.TotalTime) &&
                (!context.MainCamera || camera->CameraId == context.MainCamera->CameraId);
        }

        const GridSimulationFrameInput* FindInput(const ViewRenderContext& context, Identity domain)
        {
            if (context.SnapshotGridSimulationInputs)
            {
                for (const auto& input : *context.SnapshotGridSimulationInputs)
                {
                    if (input.Domain == domain)
                    {
                        return &input;
                    }
                }
            }
            return nullptr;
        }

        void BindConstants(RHI::IDescriptorSet& set, uint32_t binding, const FrameUploadAllocation& data)
        {
            set.BindConstantBuffer(binding, data.Buffer, data.GetOffset32(), data.GetSize32());
        }
    } // 無名名前空間

    struct GridSimulation::Domain
    {
        GridSimulationDomainDesc Desc;
        GridSimulationFrameInput RenderInput; // 領域名が無効な間はゲームスレッドの入力を使う。
        uint64_t RegistrationId = 0;
        FrameResourceGeneration InputGeneration;
        Container::VariableArray<GridInfo> Grids;
        DomainResources Resources;
        uint64_t MemoryBytes = 0u;
        uint64_t LastUse = 0u;
        bool bCanPrepare = false;
        bool bRefused = false;
        bool bStopped = false;
#if NORVES_ENABLE_LOGGING
        bool bWarnedFrame = false;
#endif
        DomainState Recorded;
        DomainState Prepared;
        GridSimulationPlan Plan;
        Container::VariableArray<RHI::DescriptorSetPtr> Sets;
        bool bPrepared = false;

        bool IsResident() const { return static_cast<bool>(Resources.Textures[0][0]); }

        const GridSimulationFrameInput* GetInput(const ViewRenderContext& context) const
        {
            return RenderInput.Domain.IsValid() ? &RenderInput : FindInput(context, Desc.Name);
        }

        const GridSimulationSettings& SettingsFor(const GridSimulationFrameInput* input) const
        {
            return input && input->bOverrideSettings ? input->Settings : Desc.DefaultSettings;
        }

        void Evict()
        {
            for (auto& grid : Resources.Textures)
            {
                for (auto& texture : grid)
                {
                    texture.reset();
                }
            }
            Recorded = {};
            Prepared = {};
            Plan = {};
            Sets.clear();
            bPrepared = false;
        }

        const DomainState& Published() const { return bPrepared ? Prepared : Recorded; }

        const GridPipeline& GetPipeline(const GridSimulationDispatch& dispatch) const
        {
            if (dispatch.Kind == GridSimulationDispatchKind::Window)
            {
                const auto& grid = Desc.Grids[dispatch.Writes[0].Grid];
                return Resources.Windows[static_cast<size_t>(grid.Dimension)][static_cast<size_t>(grid.Format)];
            }
            return Resources.Stages[dispatch.StageIndex];
        }

        void WarnFrame()
        {
#if NORVES_ENABLE_LOGGING
            if (!bWarnedFrame)
            {
                NORVES_LOG_WARNING("GridSimulation", "領域「%s」の更新資源を借りられないため、前の状態を使います。",
                    Desc.Name.ToString().c_str());
                bWarnedFrame = true;
            }
#endif
        }

        bool CreateResources(RHI::IDevice& device, ShaderManager& shaders, RHI::SamplerPtr& sampler);
        bool EnsureResources(RHI::IDevice* device, ShaderManager* shaders, RHI::SamplerPtr& sampler);
        bool BindWindow(FrameResourceLane& lane, const GridSimulationDispatch& dispatch, RHI::IDescriptorSet& set);
        bool BindStage(FrameResourceLane& lane, const GridSimulationDispatch& dispatch, RHI::IDescriptorSet& set,
            const GridSimulationStageHeader& common, const FrameUploadAllocation& inputs, const RHI::SamplerPtr& sampler);
        bool PrepareSets(FrameResourceLane& lane, const GridSimulationFrameInput* input,
            const GridSimulationSettings& settings, const GridSimulationWindowResult& window, const RHI::SamplerPtr& sampler);
        void Prepare(const ViewRenderContext& context, const CameraProxy& camera, RHI::IDevice* device, RHI::SamplerPtr& sampler);
        bool Declare(RenderGraphBuilder& builder, const RHI::ICommandList& commands) const;
        void Execute(RHI::ICommandList& commands);
    };

    GridSimulation::GridSimulation() = default;
    GridSimulation::~GridSimulation() = default;

    size_t GridSimulation::FindDomain(Identity name) const
    {
        for (size_t i = 0; i < m_Domains.size(); ++i)
        {
            if (m_Domains[i]->Desc.Name == name)
            {
                return i;
            }
        }
        return m_Domains.size();
    }

    void GridSimulation::SetMemorySettings(const GridSimulationMemorySettings& settings)
    {
        m_MemorySettings = settings;
    }

    const GridSimulationMemorySettings& GridSimulation::GetMemorySettings() const
    {
        return m_MemorySettings;
    }

    GridSimulationMemoryState GridSimulation::GetMemoryState() const
    {
        GridSimulationMemoryState state;
        state.LimitBytes = m_MemorySettings.LimitBytes;
        for (const auto& domain : m_Domains)
        {
            if (domain->IsResident())
            {
                state.UsedBytes += domain->MemoryBytes;
                ++state.ResidentDomains;
            }
            else if (domain->bRefused)
            {
                ++state.RefusedDomains;
            }
        }
        return state;
    }

    bool GridSimulation::RegisterDomain(const GridSimulationDomainDesc& desc)
    {
        Container::String error;
        if (!ValidateGridSimulationDomain(desc, error))
        {
            NORVES_LOG_WARNING("GridSimulation", "%s", error.c_str());
            return false;
        }
        const uint64_t bytes = GetGridSimulationMemoryBytes(desc);
        if (bytes > m_MemorySettings.LimitBytes)
        {
            NORVES_LOG_WARNING("GridSimulation", "領域「%s」の画像に必要な %.9g MiB が上限の %.9g MiB を超えるため、登録できません。",
                desc.Name.ToString().c_str(), bytes / 1048576.0, m_MemorySettings.LimitBytes / 1048576.0);
            return false;
        }
        const size_t index = FindDomain(desc.Name);
        if (index == m_Domains.size() && index >= GridSimulationMaxDomains)
        {
            NORVES_LOG_WARNING("GridSimulation", "領域数が上限に達したため、領域「%s」を登録できません。",
                desc.Name.ToString().c_str());
            return false;
        }

        // 区切りの点や末尾の .Previous を含む名前でも、グラフへ同名の画像を二度公開しない。
        Container::UnorderedSet<Identity, Identity::Hasher> names;
        for (const auto& other : m_Domains)
        {
            if (other->Desc.Name != desc.Name)
            {
                for (const auto& grid : other->Grids)
                {
                    names.insert(grid.Names[0]);
                    names.insert(grid.Names[1]);
                }
            }
        }

        auto domain = Container::MakeUnique<Domain>();
        domain->Desc = desc;
        domain->MemoryBytes = bytes;
        domain->Grids.reserve(desc.Grids.size());
        domain->Desc.DefaultSettings = SanitizeGridSimulationSettings(desc.DefaultSettings);
        const Container::String prefix = "GridSimulation." + desc.Name.ToString() + ".";
        for (uint32_t i = 0; i < desc.Grids.size(); ++i)
        {
            const auto& grid = desc.Grids[i];
            const Container::String name = prefix + grid.Name.ToString();
            GridInfo info;
            info.Names[0] = Identity(name);
            info.Names[1] = Identity(name + ".Previous");
            for (Identity published : info.Names)
            {
                if (!names.insert(published).second)
                {
                    NORVES_LOG_WARNING("GridSimulation", "領域「%s」の画像の公開名「%s」が重複しています。",
                        desc.Name.ToString().c_str(), published.ToString().c_str());
                    return false;
                }
            }
            info.BufferCount = GridSimulationGridHasTwoBuffers(desc, i) ? 2u : 1u;
            info.CellSizeMeters = desc.CellSizeMeters * static_cast<float>(1u << grid.DownsampleShift);
            domain->Grids.push_back(info);
        }

        domain->RegistrationId = ++m_LastRegistrationId;
        if (index < m_Domains.size())
        {
            m_Domains[index] = std::move(domain);
        }
        else
        {
            m_Domains.push_back(std::move(domain));
        }
        return true;
    }

    bool GridSimulation::UnregisterDomain(Identity domain)
    {
        const size_t index = FindDomain(domain);
        if (index == m_Domains.size())
        {
            return false;
        }
        m_Domains.erase(m_Domains.begin() + index);
        if (m_Domains.empty())
        {
            m_Sampler.reset();
        }
        return true;
    }

    bool GridSimulation::CanUpdate(const ViewRenderContext& context)
    {
        return IsMainView(context) && context.FrameResources && context.FrameResources->IsRecording();
    }

    bool GridSimulation::SetDomainInput(const ViewRenderContext& context, const GridSimulationFrameInput& input)
    {
        if (!CanUpdate(context))
        {
            return false;
        }
        const size_t index = FindDomain(input.Domain);
        if (index == m_Domains.size())
        {
            return false;
        }

        Container::VariableArray<GridSimulationFrameInput> sanitized;
        if (SanitizeGridSimulationFrameInputs({&input, 1u}, sanitized) == 0u)
        {
            return false;
        }
        auto& stored = m_Domains[index]->RenderInput;
        sanitized.front().bReset = stored.bReset || sanitized.front().bReset;
        stored = std::move(sanitized.front());
        m_Domains[index]->InputGeneration = context.FrameResources->GetGeneration();
        return true;
    }

    bool GridSimulation::SetStageConstants(Identity domain, Identity stage, Container::Span<const uint8_t> bytes)
    {
        const size_t index = FindDomain(domain);
        if (index == m_Domains.size())
        {
            return false;
        }
        auto& desc = m_Domains[index]->Desc;
        const int32_t stageIndex = FindGridSimulationStage(desc, stage);
        if (stageIndex < 0 || desc.Stages[stageIndex].Constants.size() != bytes.size() ||
            (!bytes.empty() && !bytes.data()))
        {
            return false;
        }
        if (!bytes.empty())
        {
            std::copy_n(bytes.data(), bytes.size(), desc.Stages[stageIndex].Constants.data());
        }
        return true;
    }

    bool GridSimulation::SetStageIterations(Identity domain, Identity stage, uint32_t iterations)
    {
        const size_t index = FindDomain(domain);
        if (index == m_Domains.size())
        {
            return false;
        }
        auto& desc = m_Domains[index]->Desc;
        const int32_t stageIndex = FindGridSimulationStage(desc, stage);
        if (stageIndex < 0)
        {
            return false;
        }
        if (desc.Stages[stageIndex].Iterations == iterations)
        {
            return true;
        }

        auto candidate = desc;
        candidate.Stages[stageIndex].Iterations = iterations;
        Container::String error;
        if (!ValidateGridSimulationDomain(candidate, error))
        {
            return false;
        }
        desc.Stages[stageIndex].Iterations = iterations;
        return true;
    }

    uint32_t GridSimulation::GetDomainCount() const
    {
        return static_cast<uint32_t>(m_Domains.size());
    }

    bool GridSimulation::HasDomain(Identity domain) const
    {
        return FindDomain(domain) != m_Domains.size();
    }

    uint64_t GridSimulation::GetDomainRegistrationId(Identity domain) const
    {
        const size_t index = FindDomain(domain);
        return index == m_Domains.size() ? 0 : m_Domains[index]->RegistrationId;
    }

    bool GridSimulation::HasDomains() const
    {
        return !m_Domains.empty();
    }

    bool GridSimulation::GetGridState(Identity domain, Identity grid, GridSimulationGridState& outState) const
    {
        outState = {};
        const size_t index = FindDomain(domain);
        if (index == m_Domains.size())
        {
            return false;
        }
        const auto& entry = *m_Domains[index];
        const int32_t i = FindGridSimulationGrid(entry.Desc, grid);
        if (i < 0)
        {
            return false;
        }
        const auto& info = entry.Grids[i];
        const auto& state = entry.Published();
        const uint8_t current = state.CurrentBuffer[i];
        const uint8_t previous = info.BufferCount == 2u ? 1u - current : current;
        const auto& origin = state.Origins[i][current];
        const auto& oldOrigin = state.Origins[i][previous];
        outState.Current = entry.Resources.Textures[i][current];
        outState.Previous = entry.Resources.Textures[i][previous];
        outState.CurrentName = info.Names[0];
        outState.PreviousName = info.Names[1];
        outState.CurrentOriginXZ[0] = origin.X;
        outState.CurrentOriginXZ[1] = origin.Z;
        outState.PreviousOriginXZ[0] = oldOrigin.X;
        outState.PreviousOriginXZ[1] = oldOrigin.Z;
        outState.CurrentOriginY = origin.Y;
        outState.PreviousOriginY = oldOrigin.Y;
        outState.Dimension = entry.Desc.Grids[i].Dimension;
        outState.Depth = GetGridSimulationGridDepth(entry.Desc, i);
        outState.CellSizeMeters = info.CellSizeMeters;
        outState.Width = GetGridSimulationGridWidth(entry.Desc, i);
        outState.Height = GetGridSimulationGridHeight(entry.Desc, i);
        outState.Alpha = state.Clock.Alpha;
        outState.StepSeconds = state.StepSeconds;
        outState.bValid = origin.bValid;
        outState.bPreviousValid = oldOrigin.bValid;
        return true;
    }

    void GridSimulation::Initialize(const ViewRenderContext& context)
    {
        m_Device = context.Device;
    }

    void GridSimulation::Shutdown()
    {
        m_Domains.clear();
        m_PreparedGeneration = {};
        m_UpdateOrder = 0u;
        m_Sampler.reset();
        m_Device = nullptr;
    }

    bool GridSimulation::Domain::CreateResources(RHI::IDevice& device, ShaderManager& shaders, RHI::SamplerPtr& sampler)
    {
        bool bChecked[std::size(GridFormats)] = {};
        for (const auto& stage : Desc.Stages)
        {
            for (const auto& read : stage.Reads)
            {
                const auto& grid = Desc.Grids[FindGridSimulationGrid(Desc, read.Grid)];
                const size_t formatIndex = static_cast<size_t>(grid.Format);
                const auto& format = GridFormats[formatIndex];
                if (!bChecked[formatIndex] && !device.IsFormatSupported(format.Format, RHI::FormatUsage::SampledLinear))
                {
                    return false;
                }
                bChecked[formatIndex] = true;
            }
        }

        // 作業画像を含め、領域の全画像を作れると分かってから確保する。
        struct PendingTexture
        {
            RHI::TextureDesc Desc;
            RHI::TexturePtr* Target;
        };
        PendingTexture pending[GridSimulationMaxGridsPerDomain * (GridSimulationWorkBuffer + 1u)];
        size_t count = 0;
        for (uint32_t i = 0; i < Grids.size(); ++i)
        {
            const auto& grid = Desc.Grids[i];
            const auto& format = GridFormats[static_cast<size_t>(grid.Format)];
            if (format.bExtended && !device.GetCapabilities().bShaderStorageImageExtendedFormats)
            {
                return false;
            }
            RHI::TextureDesc texture;
            texture.Width = GetGridSimulationGridWidth(Desc, i);
            texture.Height = GetGridSimulationGridHeight(Desc, i);
            texture.Depth = GetGridSimulationGridDepth(Desc, i);
            texture.Dimension = grid.Dimension == GridSimulationDimension::Grid3D ?
                RHI::TextureDimension::Texture3D : RHI::TextureDimension::Texture2D;
            texture.TextureFormat = format.Format;
            texture.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::ShaderWrite;
            for (uint8_t buffer = 0; buffer < Grids[i].BufferCount; ++buffer)
            {
                texture.DebugName = Grids[i].Names[buffer].GetView().data();
                pending[count++] = {texture, &Resources.Textures[i][buffer]};
            }
            if (Desc.bWorldWindow)
            {
                Resources.WorkOwner[i] = static_cast<uint8_t>(GetGridSimulationWorkGrid(Desc, i));
                if (Resources.WorkOwner[i] == i)
                {
                    const Identity workName("GridSimulationWork." + Desc.Name.ToString() + "." + grid.Name.ToString());
                    texture.DebugName = workName.GetView().data();
                    pending[count++] = {texture, &Resources.Textures[i][GridSimulationWorkBuffer]};
                }
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            if (!device.IsTextureSupported(pending[i].Desc))
            {
                return false;
            }
        }

        for (const auto& grid : Desc.Grids)
        {
            const size_t formatIndex = static_cast<size_t>(grid.Format);
            const auto& format = GridFormats[formatIndex];
            auto& window = Resources.Windows[static_cast<size_t>(grid.Dimension)][formatIndex];
            const char* path = grid.Dimension == GridSimulationDimension::Grid3D ? format.WindowShader3D : format.WindowShader;
            if (!window.Pipeline && !window.Create(device, shaders, path, nullptr))
            {
                return false;
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            auto& target = *pending[i].Target;
            target = device.CreateTexture(pending[i].Desc);
            if (!target)
            {
                return false;
            }
        }

        Resources.Stages.resize(Desc.Stages.size());
        for (size_t i = 0; i < Desc.Stages.size(); ++i)
        {
            const auto& stage = Desc.Stages[i];
            if (!Resources.Stages[i].Pipeline && !Resources.Stages[i].Create(device, shaders, stage.ShaderPath, &stage))
            {
                return false;
            }
            if (!stage.Reads.empty() && !sampler)
            {
                RHI::SamplerDesc desc;
                desc.filterMin = RHI::FilterMode::Linear;
                desc.filterMag = RHI::FilterMode::Linear;
                desc.filterMip = RHI::FilterMode::Point;
                desc.addressU = RHI::TextureAddressMode::Clamp;
                desc.addressV = RHI::TextureAddressMode::Clamp;
                desc.addressW = RHI::TextureAddressMode::Clamp;
                sampler = device.CreateSampler(desc);
                if (!sampler)
                {
                    return false;
                }
            }
        }
        return true;
    }

    bool GridSimulation::Domain::EnsureResources(RHI::IDevice* device, ShaderManager* shaders, RHI::SamplerPtr& sampler)
    {
        if (IsResident())
        {
            return true;
        }
        try
        {
            if (device && shaders && CreateResources(*device, *shaders, sampler))
            {
                return true;
            }
        }
        catch (const std::exception&)
        {
            // 作成途中の資源も、失敗を戻り値で受けたときと同じように手放す。
        }
        Resources = {};
        bStopped = true;
        NORVES_LOG_WARNING("GridSimulation", "領域「%s」の画像形式、線形補間、シェーダーまたはパイプラインを利用できないため、この領域を停止します。",
            Desc.Name.ToString().c_str());
        return false;
    }

    bool GridSimulation::Domain::BindWindow(FrameResourceLane& lane, const GridSimulationDispatch& dispatch,
        RHI::IDescriptorSet& set)
    {
        const auto& grid = Desc.Grids[dispatch.Writes[0].Grid];
        GridSimulationWindowConstants constants;
        constants.Shift[0] = dispatch.WindowShift[0];
        constants.Shift[1] = dispatch.WindowShift[1];
        constants.Resolution[0] = dispatch.Width;
        constants.Resolution[1] = dispatch.Height;
        constants.ShiftY = dispatch.WindowShift[2];
        constants.ResolutionY = dispatch.Depth;
        std::copy_n(grid.InitialValue, 4u, constants.InitialValue);
        std::copy_n(grid.BoundaryValue, 4u, constants.BoundaryValue);
        constants.bReset = dispatch.bWindowReset ? 1u : 0u;
        const auto data = lane.AllocateConstants(constants);
        if (!data.IsValid())
        {
            return false;
        }
        set.BindStorageTexture(0u, Resources.Texture(dispatch.Reads[0]));
        set.BindStorageTexture(1u, Resources.Texture(dispatch.Writes[0]));
        BindConstants(set, 2u, data);
        return true;
    }

    bool GridSimulation::Domain::BindStage(FrameResourceLane& lane, const GridSimulationDispatch& dispatch,
        RHI::IDescriptorSet& set, const GridSimulationStageHeader& common, const FrameUploadAllocation& inputs,
        const RHI::SamplerPtr& sampler)
    {
        const uint8_t grid = dispatch.Writes[0].Grid;
        const int32_t divisor = 1 << Desc.Grids[grid].DownsampleShift;
        GridSimulationStageHeader header = common;
        header.Shift[0] /= divisor;
        header.Shift[1] /= divisor;
        header.Resolution[0] = dispatch.Width;
        header.Resolution[1] = dispatch.Height;
        header.ShiftY = Desc.Grids[grid].Dimension == GridSimulationDimension::Grid3D ? common.ShiftY / divisor : 0;
        header.ResolutionY = dispatch.Depth;
        header.CellSizeMeters = Grids[grid].CellSizeMeters;
        header.StepIndex = dispatch.StepIndex;
        header.IterationIndex = dispatch.IterationIndex;
        header.TimeSeconds = static_cast<float>(Recorded.SimulationSeconds +
            (dispatch.StepIndex + 1u) * static_cast<double>(header.StepSeconds));

        const auto& bytes = Desc.Stages[dispatch.StageIndex].Constants;
        const uint8_t empty[16] = {};
        const auto headerData = lane.AllocateConstants(header);
        const auto constants = bytes.empty() ? lane.AllocateConstants(empty) :
            lane.AllocateUploadData(bytes.data(), bytes.size(), FrameUploadUsage::Constants);
        if (!headerData.IsValid() || !constants.IsValid())
        {
            return false;
        }
        BindConstants(set, 0u, headerData);
        BindConstants(set, 1u, constants);
        set.BindStorageBuffer(2u, inputs.Buffer, inputs.GetOffset32(), inputs.GetSize32());
        uint32_t binding = 3u;
        for (uint32_t i = 0; i < dispatch.ReadCount; ++i)
        {
            set.BindTexture(binding, Resources.Texture(dispatch.Reads[i]));
            set.BindSampler(binding, sampler);
            ++binding;
        }
        for (uint32_t i = 0; i < dispatch.WriteCount; ++i)
        {
            set.BindStorageTexture(binding++, Resources.Texture(dispatch.Writes[i]));
        }
        return true;
    }

    bool GridSimulation::Domain::PrepareSets(FrameResourceLane& lane, const GridSimulationFrameInput* input,
        const GridSimulationSettings& settings, const GridSimulationWindowResult& window, const RHI::SamplerPtr& sampler)
    {
        GridSimulationStageHeader common;
        FrameUploadAllocation inputs;
        if (Prepared.Clock.StepCount > 0u && !Desc.Stages.empty())
        {
            // 初期化では段を回さない。各軸の移動量はその軸の長さより小さい。
            common.Shift[0] = static_cast<int32_t>(window.ShiftX);
            common.Shift[1] = static_cast<int32_t>(window.ShiftZ);
            common.OriginXZ[0] = static_cast<float>(window.OriginXMeters);
            common.OriginXZ[1] = static_cast<float>(window.OriginZMeters);
            common.ShiftY = static_cast<int32_t>(window.ShiftY);
            common.OriginY = static_cast<float>(window.OriginYMeters);
            common.StepSeconds = settings.FixedStepSeconds;
            common.InputCount = input ? static_cast<uint32_t>(std::min<size_t>(Desc.MaxInputs, input->Inputs.size())) : 0u;
            common.bReset = window.bReset ? 1u : 0u;
            common.Alpha = Prepared.Clock.Alpha;
            common.StepCount = Prepared.Clock.StepCount;
            std::copy_n(settings.Params, GridSimulationParamCount, common.Params);

            // 0 件でも読み取り範囲を 1 件分確保する。すべての段と刻みで同じ範囲を使う。
            const GridSimulationInput empty{};
            inputs = lane.AllocateUploadData(common.InputCount ? input->Inputs.data() : &empty,
                std::max(1u, common.InputCount) * sizeof(GridSimulationInput), FrameUploadUsage::Storage);
            if (!inputs.IsValid())
            {
                return false;
            }
        }

        Sets.reserve(Plan.Dispatches.size());
        for (const auto& dispatch : Plan.Dispatches)
        {
            const auto allocation = lane.AllocateDescriptorSet(GetPipeline(dispatch).Layout);
            if (!allocation.IsValid())
            {
                return false;
            }
            const bool bBound = dispatch.Kind == GridSimulationDispatchKind::Window ?
                BindWindow(lane, dispatch, *allocation.Set) :
                BindStage(lane, dispatch, *allocation.Set, common, inputs, sampler);
            if (!bBound)
            {
                return false;
            }
            Sets.push_back(allocation.Set);
        }
        return true;
    }

    void GridSimulation::Domain::Prepare(const ViewRenderContext& context, const CameraProxy& camera,
        RHI::IDevice* device, RHI::SamplerPtr& sampler)
    {
        if (bStopped)
        {
            return;
        }
        const auto* input = GetInput(context);
        const auto& settings = SettingsFor(input);
        if (!settings.bEnabled)
        {
            if (Recorded.Window.bValid)
            {
                Recorded.LastUpdateTime = context.TotalTime;
            }
            return;
        }

        GridSimulationWindowResult window;
        if (Desc.bWorldWindow)
        {
            const bool bHasCenter = input && input->bHasCenter;
            window = CalculateGridSimulationWindow(Recorded.Window,
                bHasCenter ? input->CenterXMeters : camera.PositionX, bHasCenter ? input->CenterZMeters : camera.PositionZ,
                Desc.CellSizeMeters, Desc.Width, Desc.Height, GetGridSimulationSnapCells(Desc), settings.WindowJumpCells,
                bHasCenter ? input->CenterYMeters : camera.PositionY, Desc.Depth, GetGridSimulationSnapCellsY(Desc));
            if (!window.Origin.bValid || !std::isfinite(static_cast<float>(window.OriginXMeters)) ||
                !std::isfinite(static_cast<float>(window.OriginZMeters)) ||
                !std::isfinite(static_cast<float>(window.OriginYMeters)))
            {
                return;
            }
        }
        else
        {
            window.Origin.bValid = true;
            window.bReset = !Recorded.Window.bValid;
        }

        const double dt = Recorded.Window.bValid ? context.TotalTime - Recorded.LastUpdateTime : 0.0;
        window.bReset = window.bReset || (input && input->bReset) || dt < 0.0 || !IsResident();
        Prepared = Recorded;
        Prepared.StepSeconds = settings.FixedStepSeconds;
        if (window.bReset)
        {
            window.ShiftX = 0;
            window.ShiftZ = 0;
            window.ShiftY = 0;
            Prepared.Clock = {};
            Prepared.SimulationSeconds = 0.0;
        }
        else
        {
            const uint32_t limit = GetGridSimulationStepLimit(Desc, settings.MaxStepsPerFrame);
            Prepared.Clock = AdvanceGridSimulationClock(Recorded.Clock.RemainderSeconds, dt, settings, limit);
        }

        Prepared.LastUpdateTime = context.TotalTime;
        Prepared.SimulationSeconds += Prepared.Clock.StepCount * static_cast<double>(Prepared.StepSeconds);
        if (!window.bReset && !window.ShiftX && !window.ShiftZ && !window.ShiftY &&
            (!Prepared.Clock.StepCount || Desc.Stages.empty()))
        {
            // GPU に記録する計算がないので、段がなくても進んだ刻みを含めて時計を確定する。
            Recorded = Prepared;
            return;
        }

        GridSimulationPlanInput planInput;
        planInput.Domain = &Desc;
        std::copy_n(Recorded.CurrentBuffer, Grids.size(), planInput.CurrentBuffer);
        planInput.StepCount = Prepared.Clock.StepCount;
        planInput.bReset = window.bReset;
        planInput.ShiftX = window.ShiftX;
        planInput.ShiftZ = window.ShiftZ;
        planInput.ShiftY = window.ShiftY;
        if (!BuildGridSimulationPlan(planInput, Plan) || !EnsureResources(device, context.ShaderMgr, sampler))
        {
            return;
        }
        if (!PrepareSets(*context.FrameResources, input, settings, window, sampler))
        {
            WarnFrame();
            return;
        }

        Prepared.Window = window.Origin;
        for (uint32_t i = 0; i < Grids.size(); ++i)
        {
            Prepared.CurrentBuffer[i] = Plan.CurrentBuffer[i];
            for (uint8_t buffer = 0; buffer < Grids[i].BufferCount; ++buffer)
            {
                // Y だけ動いたときも、読み取り可能な 2 次元画像の公開原点をそろえる。
                auto& origin = Prepared.Origins[i][buffer];
                if (Plan.bAtNewOrigin[i][buffer] && (Plan.bWritten[i][buffer] || origin.bValid))
                {
                    origin = {window.OriginXMeters, window.OriginYMeters, window.OriginZMeters, true};
                }
            }
        }
        bPrepared = true;
    }

    bool GridSimulation::Domain::Declare(RenderGraphBuilder& builder, const RHI::ICommandList& commands) const
    {
        const auto& state = Published();
        if (!state.Window.bValid)
        {
            return false;
        }
        for (uint32_t i = 0; i < Grids.size(); ++i)
        {
            const auto& grid = Grids[i];
            RGResourceHandle handle;
            for (uint8_t role = 0; role < 2u; ++role)
            {
                // 1 枚の格子は、同じハンドルを 2 つの名前で公開する。読み書きの宣言は 1 回だけ。
                if (role < grid.BufferCount)
                {
                    const uint8_t buffer = state.CurrentBuffer[i] ^ role;
                    const auto& texture = Resources.Textures[i][buffer];
                    handle = builder.ImportTexture(texture, GetGridTextureState(commands, texture),
                        grid.Names[role].GetView().data());
                    if (bPrepared && !Plan.Dispatches.empty() && Plan.bWritten[i][buffer])
                    {
                        builder.Write(handle, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::ShaderResource);
                    }
                    else
                    {
                        builder.Read(handle, RHI::ResourceState::ShaderResource);
                    }
                }
                builder.PublishTexture(grid.Names[role], handle);
            }
        }
        return true;
    }

    void GridSimulation::PlanMemory(const ViewRenderContext& context)
    {
        GridSimulationMemoryEntry entries[GridSimulationMaxDomains];
        GridSimulationMemoryAction actions[GridSimulationMaxDomains];
        const size_t count = m_Domains.size();
        for (size_t i = 0; i < count; ++i)
        {
            const auto& domain = *m_Domains[i];
            const auto* input = domain.GetInput(context);
            const bool bWanted = !domain.bStopped && domain.SettingsFor(input).bEnabled;
            entries[i] = {domain.MemoryBytes, domain.LastUse, domain.IsResident(), bWanted};
        }
        PlanGridSimulationMemory({entries, count}, m_MemorySettings.LimitBytes, {actions, count});

        // 作成やグラフへの公開を始める前に、全領域で不要になった画像を手放す。
        ++m_UpdateOrder;
        using Action = GridSimulationMemoryAction;
        for (size_t i = 0; i < count; ++i)
        {
            auto& domain = *m_Domains[i];
            const auto action = actions[i];
            domain.bCanPrepare = action == Action::Keep || action == Action::Create;
            if (action == Action::Evict)
            {
                domain.Evict();
                NORVES_LOG_WARNING("GridSimulation", "メモリの上限に収めるため、領域「%s」の画像を手放しました。",
                    domain.Desc.Name.ToString().c_str());
            }
            else if (action == Action::Refuse && !domain.bRefused)
            {
                NORVES_LOG_WARNING("GridSimulation", "メモリの上限に収まらないため、領域「%s」の更新を見送ります。",
                    domain.Desc.Name.ToString().c_str());
            }
            domain.bRefused = entries[i].bWanted && !domain.bCanPrepare;
            if (entries[i].bWanted && domain.bCanPrepare)
            {
                domain.LastUse = m_UpdateOrder;
            }
        }
    }

    void GridSimulation::Prepare(const ViewRenderContext* context, RenderGraphBuilder* builder)
    {
        const bool bUpdate = context && CanUpdate(*context);
        const bool bMissingResources = context && !bUpdate && IsMainView(*context);
        // Setup と Declare が同じフレームで呼ばれたら、先に準備した画像と記述子を使う。
        const bool bReuse = bUpdate && context->FrameResources->IsCurrent(m_PreparedGeneration);
        if (bUpdate && !bReuse)
        {
            // 格子の更新を休んだフレームに届いた入力は、今回の入力に数えない。
            for (size_t i = m_Domains.size(); i > 0; --i)
            {
                auto& domain = *m_Domains[i - 1];
                if (domain.Desc.bRequireInputEachUpdate && !context->FrameResources->IsCurrent(domain.InputGeneration))
                {
                    UnregisterDomain(domain.Desc.Name);
                }
            }
            PlanMemory(*context);
            m_PreparedGeneration = context->FrameResources->GetGeneration();
        }

        bool bDeclared = false;
        for (auto& domain : m_Domains)
        {
            if (!bReuse)
            {
                // 前のグラフが宣言だけで終わった場合も、記録済みの状態から始める。
                domain->bPrepared = false;
                domain->Sets.clear();
                domain->Plan.Dispatches.clear();
                if (bUpdate && domain->bCanPrepare)
                {
                    try
                    {
                        domain->Prepare(*context, *context->GetActiveCamera(), m_Device, m_Sampler);
                    }
                    catch (const std::exception&)
                    {
                        domain->WarnFrame();
                    }
                }
                else if (bMissingResources && !domain->bStopped &&
                    domain->SettingsFor(domain->GetInput(*context)).bEnabled)
                {
                    domain->WarnFrame();
                }
            }
            if (builder && context && context->CommandList && domain->Declare(*builder, *context->CommandList))
            {
                bDeclared = true;
            }
        }
        if (bDeclared)
        {
            builder->PreserveInsertionOrder();
        }
    }

    void GridSimulation::Domain::Execute(RHI::ICommandList& commands)
    {
        if (!bPrepared || Plan.Dispatches.empty())
        {
            return;
        }
        for (const auto& set : Sets)
        {
            if (!set || set->IsExpired())
            {
                bPrepared = false;
                WarnFrame();
                return;
            }
        }

        // グラフが開始時の障壁を張った場合も、直接実行する場合も、現在の状態を起点にする。
        RHI::ResourceState states[GridSimulationMaxGridsPerDomain][GridSimulationWorkBuffer + 1u] = {};
        for (uint8_t grid = 0; grid < Grids.size(); ++grid)
        {
            for (uint8_t buffer = 0; buffer < Grids[grid].BufferCount; ++buffer)
            {
                states[grid][buffer] = GetGridTextureState(commands, Resources.Textures[grid][buffer]);
            }
            const auto& work = Resources.Textures[grid][GridSimulationWorkBuffer];
            if (work)
            {
                states[grid][GridSimulationWorkBuffer] = GetGridTextureState(commands, work);
            }
        }
        const auto transition = [&](GridSimulationBufferRef ref, RHI::ResourceState after)
        {
            auto& before = states[Resources.TextureGrid(ref)][ref.Buffer];
            // 作業画像への書き込み直後の読み取りなど、同じ状態でも障壁が必要。
            if (before != after || after == RHI::ResourceState::UnorderedAccess)
            {
                commands.TextureBarrier(Resources.Texture(ref), before, after);
                before = after;
            }
        };

        for (size_t i = 0; i < Plan.Dispatches.size(); ++i)
        {
            const auto& dispatch = Plan.Dispatches[i];
            const bool bWindow = dispatch.Kind == GridSimulationDispatchKind::Window;
            // 初期化時は読み書きの束縛が同じ画像を指し、書き込みだけを行う。
            if (!dispatch.bWindowReset)
            {
                for (uint32_t read = 0; read < dispatch.ReadCount; ++read)
                {
                    transition(dispatch.Reads[read], bWindow ? RHI::ResourceState::UnorderedAccess :
                        RHI::ResourceState::ShaderResource);
                }
            }
            for (uint32_t write = 0; write < dispatch.WriteCount; ++write)
            {
                transition(dispatch.Writes[write], RHI::ResourceState::UnorderedAccess);
            }

            // サンプラー付き画像の記述子は、読み取り用に遷移した後の状態で書き込む。
            Sets[i]->Update();
            commands.SetPipeline(GetPipeline(dispatch).Pipeline);
            commands.SetDescriptorSet(Sets[i], 0u);
            const bool b3D = Desc.Grids[dispatch.Writes[0].Grid].Dimension == GridSimulationDimension::Grid3D;
            const uint32_t size = b3D ? GridSimulationGroupSize3D : GridSimulationGroupSize;
            commands.Dispatch((dispatch.Width + size - 1u) / size, (dispatch.Height + size - 1u) / size,
                b3D ? (dispatch.Depth + size - 1u) / size : 1u);
        }

        for (uint8_t grid = 0; grid < Grids.size(); ++grid)
        {
            for (uint8_t buffer = 0; buffer < Grids[grid].BufferCount; ++buffer)
            {
                transition({grid, buffer}, RHI::ResourceState::ShaderResource);
            }
        }
        Recorded = Prepared;
        // 初期化のフレームには全画像を初期化する処理だけが並ぶ。
        if (Plan.Dispatches.front().bWindowReset)
        {
            RenderInput.bReset = false;
        }
        bPrepared = false;
        Sets.clear();
    }

    void GridSimulation::Execute(ViewRenderContext& context)
    {
        if (context.CommandList)
        {
            for (auto& domain : m_Domains)
            {
                domain->Execute(*context.CommandList);
            }
        }
    }
} // 名前空間 NorvesLib::Core::Rendering
