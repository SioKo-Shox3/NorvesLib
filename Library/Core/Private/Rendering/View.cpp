#include "Rendering/View.h"
#include "Rendering/Viewport.h"
#include "GBufferDebugPass.h"
#include "Rendering/IViewPass.h"
#include "Rendering/PresentationPass.h"
#include "Rendering/PostProcessStack.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/RenderGraph/LegacyViewPassAdapter.h"
#include "Rendering/RenderGraph/RenderGraph.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ToneMappingPass.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VignettePass.h"
#include "Rendering/VolumetricsPass.h"
#include "Rendering/CloudLayerPass.h"
#include "Debug/Stats.h"
#include "Logging/LogMacros.h"
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    View::View() = default;

    View::~View() = default;

    bool View::Initialize(const ViewSettings &settings)
    {
        if (m_bInitialized)
        {
            return false;
        }

        m_ViewType = settings.Type;
        m_Width = settings.Width;
        m_Height = settings.Height;
        m_bClearColor = settings.bClearColor;
        m_ClearColor[0] = settings.ClearColor[0];
        m_ClearColor[1] = settings.ClearColor[1];
        m_ClearColor[2] = settings.ClearColor[2];
        m_ClearColor[3] = settings.ClearColor[3];
        m_bClearDepth = settings.bClearDepth;
        m_ClearDepth = settings.ClearDepth;

        // TODO: 出力レンダーターゲット作成

        m_bInitialized = true;
        return true;
    }

    void View::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        // ポストプロセススタックの終了処理
        if (m_PostProcessStack)
        {
            m_PostProcessStack->Shutdown();
            m_PostProcessStack.reset();
        }

        // パスチェーンの終了処理
        for (auto &pass : m_Passes)
        {
            if (pass && pass->IsInitialized())
            {
                pass->Shutdown();
            }
        }
        m_Passes.clear();

        // Viewportをクリア
        for (auto &viewport : m_Viewports)
        {
            if (viewport)
            {
                viewport->Shutdown();
            }
        }
        m_Viewports.clear();

        // 出力リソース解放
        m_OutputRenderTarget = nullptr;
        m_OutputTexture = nullptr;
        ResetFrameOutput();

        m_bInitialized = false;
    }

    uint32_t View::AddViewport(Container::TSharedPtr<Viewport> viewport)
    {
        if (!viewport)
        {
            return UINT32_MAX;
        }

        uint32_t index = static_cast<uint32_t>(m_Viewports.size());
        m_Viewports.push_back(viewport);
        return index;
    }

    void View::RemoveViewport(uint32_t index)
    {
        if (index < m_Viewports.size())
        {
            m_Viewports.erase(m_Viewports.begin() + index);
        }
    }

    Container::TSharedPtr<Viewport> View::GetViewport(uint32_t index) const
    {
        if (index < m_Viewports.size())
        {
            return m_Viewports[index];
        }
        return nullptr;
    }

    Container::TSharedPtr<Viewport> View::GetMainViewport() const
    {
        if (!m_Viewports.empty())
        {
            return m_Viewports[0];
        }
        return nullptr;
    }

    void View::Render()
    {
        if (!m_bEnabled || !m_bInitialized)
        {
            return;
        }

        // 各Viewportを描画
        for (auto &viewport : m_Viewports)
        {
            if (viewport && viewport->IsEnabled())
            {
                // TODO: Viewportごとの描画
            }
        }

        // Viewportの結果を合成
        CompositeViewports();
    }

    void View::CompositeViewports()
    {
        // 全Viewportの出力を合成して、View出力に書き込み
        for (auto &viewport : m_Viewports)
        {
            if (viewport && viewport->IsEnabled())
            {
                // TODO: Viewportの出力をView出力にブレンド
            }
        }
    }

    void View::Resize(uint32_t width, uint32_t height)
    {
        if (width == m_Width && height == m_Height)
        {
            return;
        }

        m_Width = width;
        m_Height = height;

        // TODO: 出力レンダーターゲットのリサイズ
    }

    // ========================================
    // パスチェーン対応Render
    // ========================================

    void View::Render(ViewRenderContext &context)
    {
        ResetFrameOutput();
        m_bLastRenderRecordFailed = false;
        context.CurrentGraphExecutionResult = nullptr;

        if (!m_bEnabled || !m_bInitialized)
        {
            return;
        }

        if (m_Passes.empty())
        {
            // パス未登録の場合はレガシーRender()にフォールバック
            Render();
            return;
        }

        if (!context.Graph)
        {
            m_bLastRenderRecordFailed = true;
            NORVES_LOG_ERROR("View", "パスの描画に必要な描画グラフが渡されませんでした");
            return;
        }

        context.Graph->Reset();

        Container::VariableArray<LegacyViewPassAdapter> adapters;
        adapters.reserve(m_Passes.size() + (m_PostProcessStack ? m_PostProcessStack->GetPassCount() : 0u));

        {
            NORVES_STAT_SCOPE_CATEGORY("RenderGraph.Build", "RenderGraph");

            for (auto &pass : m_Passes)
            {
                if (!pass || !pass->IsEnabled())
                {
                    continue;
                }

                IRenderGraphPass* graphPass = dynamic_cast<IRenderGraphPass*>(pass.get());
                if (graphPass)
                {
                    if (!pass->IsInitialized())
                    {
#if NORVES_BUILD_DEVELOPMENT
                        ShaderLoadOwnerScope ownerScope(pass->GetName());
#endif
                        if (!pass->Initialize(context))
                        {
                            m_bLastRenderRecordFailed = true;
                            NORVES_LOG_ERROR("View",
                                             "ネイティブの描画グラフのパスの初期化に失敗しました: %s",
                                             pass->GetName());
                            return;
                        }
                    }

#if NORVES_BUILD_DEVELOPMENT
                    {
                        ShaderLoadOwnerScope ownerScope(pass->GetName());
                        pass->PrepareReloadedShaders(context);
                    }
#endif
                    context.Graph->AddPass(graphPass);
                    continue;
                }

                adapters.emplace_back(pass.get());
                context.Graph->AddPass(&adapters.back());
            }

            if (m_PostProcessStack && m_PostProcessStack->GetPassCount() > 0)
            {
                bool bHasNativePostProcessPass = false;
                for (const auto &postPass : m_PostProcessStack->GetPasses())
                {
                    if (postPass && postPass->IsEnabled() && dynamic_cast<IRenderGraphPass*>(postPass.get()))
                    {
                        bHasNativePostProcessPass = true;
                        break;
                    }
                }

                if (!bHasNativePostProcessPass)
                {
                    adapters.emplace_back(m_PostProcessStack.get());
                    context.Graph->AddPass(&adapters.back());
                }
                else
                {
                    if (!m_PostProcessStack->IsInitialized())
                    {
                        if (!m_PostProcessStack->Initialize(context))
                        {
                            m_bLastRenderRecordFailed = true;
                            NORVES_LOG_ERROR("View", "後段スタックの初期化に失敗しました");
                            return;
                        }
                    }

                    for (const auto &postPass : m_PostProcessStack->GetPasses())
                    {
                        if (!postPass || !postPass->IsEnabled())
                        {
                            continue;
                        }

                        IRenderGraphPass* graphPass = dynamic_cast<IRenderGraphPass*>(postPass.get());
                        if (graphPass)
                        {
                            // スタックの初期化後に追加したネイティブのパスも初期化する。
                            if (!postPass->IsInitialized())
                            {
#if NORVES_BUILD_DEVELOPMENT
                                ShaderLoadOwnerScope ownerScope(postPass->GetName());
#endif
                                if (!postPass->Initialize(context))
                                {
                                    m_bLastRenderRecordFailed = true;
                                    NORVES_LOG_ERROR("View",
                                                     "ネイティブの後段パスの初期化に失敗しました: %s",
                                                     postPass->GetName());
                                    return;
                                }
                            }
#if NORVES_BUILD_DEVELOPMENT
                            {
                                ShaderLoadOwnerScope ownerScope(postPass->GetName());
                                postPass->PrepareReloadedShaders(context);
                            }
#endif
                            context.Graph->AddPass(graphPass);
                            continue;
                        }

                        adapters.emplace_back(postPass.get());
                        context.Graph->AddPass(&adapters.back());
                    }
                }
            }
        }

        if (context.PresentationGraphPass)
        {
            context.Graph->AddPass(context.PresentationGraphPass);
        }

        if (context.Graph->GetPassCount() == 0)
        {
            return;
        }

        if (!context.Graph->Compile(context))
        {
            m_bLastRenderRecordFailed = true;
            NORVES_LOG_ERROR("View", "描画グラフのコンパイルに失敗しました");
            ResetFrameOutput();
            return;
        }

        RenderGraphExecutionResult executionResult = context.Graph->ExecuteWithResult(context);

        // 旧形式のパスと後段スタックの初期化の失敗も記録の失敗に数える。
        for (const LegacyViewPassAdapter& adapter : adapters)
        {
            if (adapter.HasInitializeFailed())
            {
                m_bLastRenderRecordFailed = true;
                break;
            }
        }

        if (!executionResult.bSuccess)
        {
            m_bLastRenderRecordFailed = true;
            NORVES_LOG_ERROR("View",
                             "描画グラフの実行に失敗しました（実行済みのパスは %u 個）",
                             context.Graph->GetLastExecutedPassCount());
            ResetFrameOutput();
            return;
        }

        if (context.DebugDumpCapture &&
            !context.DebugDumpCapture->bCaptured &&
            context.CurrentViewport &&
            context.CurrentViewport->ViewId == context.DebugDumpCapture->TargetSceneViewId)
        {
            context.DebugDumpCapture->bAttempted = true;
            const RGDumpStrings dump = context.Graph->BuildDebugDump(context.DebugDumpCapture->Options);
            if (!dump.Text.empty())
            {
                context.DebugDumpCapture->Text = dump.Text;
                context.DebugDumpCapture->bCaptured = true;
            }
        }

        const RenderGraphExecutionResult& lastResult = context.Graph->GetLastExecutionResult();
        // HDRのシーンの色は、SSRがあればその出力（フォグ・半透明・被写界深度・動きぼけはそこへ重なる）、
        // 無ければLightingPassの出力。
        RHI::TexturePtr sceneColorTexture;
        if (lastResult.TryGetTexture(RenderGraphResourceNames::SSRSceneColor, sceneColorTexture) ||
            lastResult.TryGetTexture(RenderGraphResourceNames::SceneColor, sceneColorTexture))
        {
            m_FrameSceneColorTexture = sceneColorTexture;
            // 撮影の HDR の書き出しが放射輝度へ戻すため、このフレームのシーンの色に掛けたプリエクスポージャを残す
            const CameraProxy* activeCamera = context.GetActiveCamera();
            m_FrameSceneColorPreExposure = ResolveSceneColorPreExposure(activeCamera);
            m_FrameSceneColorDisplay = FrameCaptureDisplayInfo{};
            if (activeCamera)
            {
                m_FrameSceneColorDisplay.bNeutralLinear = activeCamera->ToneMapCurve == CameraToneMapCurve::NeutralLinear;
                if (activeCamera->PostProcess.bValid)
                {
                    PostProcessSettings profile = activeCamera->PostProcess;
                    profile.Sanitize();
                    m_FrameSceneColorDisplay.bGradingOverride = false;
                    const PostProcessLook& look = profile.Look;
                    m_FrameSceneColorDisplay.bLookLut = look.Intensity > 0.0f &&
                        ((look.LutA != nullptr && look.LutA[0] != '\0') || (look.LutB != nullptr && look.LutB[0] != '\0'));
                    const PostProcessLens& lens = profile.Lens;
                    m_FrameSceneColorDisplay.ChromaticAberrationPixels = lens.ChromaticAberrationPixels;
                    m_FrameSceneColorDisplay.LensDirtIntensity = lens.LensDirtIntensity;
                }
                else
                {
                    const CameraGradingOverride& grading = activeCamera->GradingOverride;
                    m_FrameSceneColorDisplay.bGradingOverride = grading.bEnabled;
                    m_FrameSceneColorDisplay.Contrast = grading.Contrast;
                    m_FrameSceneColorDisplay.ContrastPivot = grading.ContrastPivot;
                    m_FrameSceneColorDisplay.Saturation = grading.Saturation;
                    m_FrameSceneColorDisplay.Temperature = grading.Temperature;
                    m_FrameSceneColorDisplay.VignetteIntensity = grading.VignetteIntensity;
                    m_FrameSceneColorDisplay.VignetteRadius = grading.VignetteRadius;
                    m_FrameSceneColorDisplay.VignetteSoftness = grading.VignetteSoftness;
                    m_FrameSceneColorDisplay.bLookLut =
                        activeCamera->LookLut.AssetPath != nullptr && activeCamera->LookLut.Intensity > 0.0f;
                    m_FrameSceneColorDisplay.ChromaticAberrationPixels = activeCamera->LensEffects.ChromaticAberrationPixels;
                    m_FrameSceneColorDisplay.LensDirtIntensity = activeCamera->LensEffects.LensDirtIntensity;
                }
            }
            // ポストのパスがこのフレームで実際に使った表示変換の値（RenderGraph の実行は終わっている）
            if (m_PostProcessStack)
            {
                auto findEnabledPass = [this](const char* name) -> IViewPass*
                {
                    IViewPass* pass = m_PostProcessStack->GetPass(name);
                    return pass && pass->IsEnabled() ? pass : nullptr;
                };
                // GetName() がその名前を返すのはそのクラスだけ
                if (IViewPass* toneMapping = findEnabledPass("ToneMappingPass"))
                {
                    m_FrameSceneColorDisplay.ToneMap =
                        static_cast<ToneMappingPass*>(toneMapping)->GetLastCaptureRecord();
                }
                if (IViewPass* vignette = findEnabledPass("VignettePass"))
                {
                    m_FrameSceneColorDisplay.Vignette = static_cast<VignettePass*>(vignette)->GetLastCaptureRecord();
                }
                m_FrameSceneColorDisplay.bBloom = findEnabledPass("BloomPass") != nullptr;
                m_FrameSceneColorDisplay.bFxaa = findEnabledPass("FXAAPass") != nullptr;
            }
        }

#if NORVES_ENABLE_STATS
        // 撮影の AOV（--capture-aov）: GBufferAovPass がこのフレームに書いた 3 枚と、そのカメラ
        for (RHI::TexturePtr& texture : m_FrameAovTextures)
        {
            texture.reset();
        }
        m_FrameAovCamera = FrameCaptureAovCamera{};
        if (IViewPass* aovPass = FindPass("GBufferAovPass"))
        {
            // GetName() がその名前を返すのはそのクラスだけ
            const FrameCaptureAovCamera& camera = static_cast<GBufferAovPass*>(aovPass)->GetLastCamera();
            RHI::TexturePtr aovSurface;
            RHI::TexturePtr aovGeometry;
            RHI::TexturePtr aovLighting;
            RHI::TexturePtr aovIds;
            if (camera.bValid && lastResult.TryGetTexture(RenderGraphResourceNames::CaptureAovSurface, aovSurface) &&
                lastResult.TryGetTexture(RenderGraphResourceNames::CaptureAovGeometry, aovGeometry) &&
                lastResult.TryGetTexture(RenderGraphResourceNames::CaptureAovLighting, aovLighting) &&
                lastResult.TryGetTexture(RenderGraphResourceNames::CaptureAovIds, aovIds))
            {
                m_FrameAovTextures[0] = aovSurface;
                m_FrameAovTextures[1] = aovGeometry;
                m_FrameAovTextures[2] = aovLighting;
                m_FrameAovTextures[3] = aovIds;
                m_FrameAovCamera = camera;
            }
        }
        // 撮影の大気の書き出し（--atmosphere-dump）: AtmosphereProbePass がこのフレームに書いた 1 枚と、その評価に使った値
        m_FrameAtmosphereProbeTexture.reset();
        m_FrameAtmosphereInfo.bValid = false;
        if (IViewPass* atmospherePass = FindPass("AtmosphereProbePass"))
        {
            // GetName() がその名前を返すのはそのクラスだけ
            const FrameCaptureAtmosphereInfo& info = static_cast<AtmosphereProbePass*>(atmospherePass)->GetLastInfo();
            RHI::TexturePtr probeTexture;
            if (info.bValid && lastResult.TryGetTexture(RenderGraphResourceNames::CaptureAtmosphereProbe, probeTexture))
            {
                m_FrameAtmosphereProbeTexture = probeTexture;
                m_FrameAtmosphereInfo = info;
            }
        }
        // 撮影の雲の書き出し（--cloud-dump）: CloudProbePass がこのフレームに書いた 1 枚と、その評価に使った値
        m_FrameCloudProbeTexture.reset();
        m_FrameCloudInfo.bValid = false;
        m_FrameCloudOpacityTexture.reset();
        if (IViewPass* cloudPass = FindPass("CloudProbePass"))
        {
            // GetName() がその名前を返すのはそのクラスだけ
            const FrameCaptureCloudInfo& info = static_cast<CloudProbePass*>(cloudPass)->GetLastInfo();
            RHI::TexturePtr probeTexture;
            if (info.bValid && lastResult.TryGetTexture(RenderGraphResourceNames::CaptureCloudProbe, probeTexture))
            {
                m_FrameCloudProbeTexture = probeTexture;
                m_FrameCloudInfo = info;
                // 全画素の雲の不透明度の画像（同じフレームに書いたときだけ。取れなければ書いていない扱いにする）
                RHI::TexturePtr opacityTexture;
                if (info.bOpacity && lastResult.TryGetTexture(RenderGraphResourceNames::CaptureCloudOpacity, opacityTexture))
                {
                    m_FrameCloudOpacityTexture = opacityTexture;
                }
                m_FrameCloudInfo.bOpacity = m_FrameCloudOpacityTexture != nullptr;
            }
        }
#endif

        RHI::TexturePtr outputTexture;
        if (lastResult.TryGetTexture(RenderGraphResourceNames::PresentationColor, outputTexture) ||
            lastResult.TryGetTexture(RenderGraphResourceNames::ToneMappedColor, outputTexture) ||
            lastResult.TryGetTexture(RenderGraphResourceNames::SSRSceneColor, outputTexture) ||
            lastResult.TryGetTexture(RenderGraphResourceNames::SceneColor, outputTexture))
        {
            SetFrameOutputTexture(outputTexture);
        }

        context.CurrentGraphExecutionResult = &lastResult;
    }

    void View::ResetFrameOutput()
    {
        m_FrameOutputTexture.reset();
        m_FrameSceneColorTexture.reset();
        m_FrameSceneColorPreExposure = 0.0f;
        m_FrameSceneColorDisplay = FrameCaptureDisplayInfo{};
        for (RHI::TexturePtr& texture : m_FrameAovTextures)
        {
            texture.reset();
        }
        m_FrameAovCamera = FrameCaptureAovCamera{};
        m_FrameAtmosphereProbeTexture.reset();
        m_FrameAtmosphereInfo.bValid = false;
        m_FrameCloudProbeTexture.reset();
        m_FrameCloudInfo.bValid = false;
        m_FrameCloudOpacityTexture.reset();
    }

    void View::SetFrameOutputTexture(RHI::TexturePtr texture)
    {
        m_FrameOutputTexture = texture;
    }

    const RHI::TexturePtr& View::GetFrameSceneColorTexture() const
    {
        return m_FrameSceneColorTexture;
    }

    // ========================================
    // パスチェーン管理
    // ========================================

    void View::AddPass(Container::TUniquePtr<IViewPass> pass)
    {
        if (pass)
        {
            NORVES_LOG_INFO("View", "Pass added: %s", pass->GetName());
            m_Passes.push_back(std::move(pass));
        }
    }

    void View::InsertPass(uint32_t index, Container::TUniquePtr<IViewPass> pass)
    {
        if (!pass)
        {
            return;
        }

        if (index >= m_Passes.size())
        {
            m_Passes.push_back(std::move(pass));
        }
        else
        {
            m_Passes.insert(m_Passes.begin() + index, std::move(pass));
        }
    }

    bool View::RemovePass(const char *name)
    {
        for (auto it = m_Passes.begin(); it != m_Passes.end(); ++it)
        {
            if (*it && std::strcmp((*it)->GetName(), name) == 0)
            {
                if ((*it)->IsInitialized())
                {
                    (*it)->Shutdown();
                }
                m_Passes.erase(it);
                NORVES_LOG_INFO("View", "Pass removed: %s", name);
                return true;
            }
        }
        return false;
    }

    IViewPass *View::FindPass(const char *name) const
    {
        for (const auto &pass : m_Passes)
        {
            if (pass && std::strcmp(pass->GetName(), name) == 0)
            {
                return pass.get();
            }
        }
        return nullptr;
    }

    void View::SetPassEnabled(const char *name, bool bEnabled)
    {
        IViewPass *pass = FindPass(name);
        if (pass)
        {
            pass->SetEnabled(bEnabled);
        }
    }

    void View::SetPostProcessStack(Container::TUniquePtr<PostProcessStack> stack)
    {
        m_PostProcessStack = std::move(stack);
    }

} // namespace NorvesLib::Core::Rendering
