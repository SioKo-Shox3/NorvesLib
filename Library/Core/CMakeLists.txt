cmake_minimum_required(VERSION 3.28)

# モジュール名の設定
set(MODULE_NAME Core)

# Vulkan SDKを検索
find_package(Vulkan REQUIRED)

# ソースファイルの定義
set(PRIVATE_SOURCES
    Private/CoreModule.cpp
    Private/Save/GameStateStore.cpp
    Private/Save/SaveContainer.cpp
    Private/Save/SaveMigration.cpp
    Private/Save/SaveService.cpp
    Private/Save/SaveSlotStore.cpp
    Private/Save/SettingsStore.cpp
    Private/Math/GeometryIntersection.cpp
    Private/Math/ConvexGeometry.cpp
    Private/Camera/CameraCollisionSolver.cpp
    Private/Camera/LockOnTarget.cpp
    Private/Camera/SceneCameraProbe.cpp
    Private/Animation/GroundQuery.cpp
    Private/Locomotion/QuadrupedLocomotionModel.cpp
    Private/Locomotion/QuadrupedLocomotionJson.cpp
    Private/Asset/AssetBinding.cpp
    Private/Asset/AssetBlob.cpp
    Private/Asset/CookedAudioLoader.cpp
    Private/Asset/CookedVideoLoader.cpp
    Private/Asset/CookedEnvironmentLoader.cpp
    Private/Asset/CookedMeshLoader.cpp
    Private/Asset/CookedMeshWireValidation.cpp
    Private/Asset/CookedSkeletalLoader.cpp
    Private/Asset/CookedSkeletalWireValidation.h
    Private/Asset/CookedSkeletalWireValidation.cpp
    Private/Asset/CookedSkeletalNameCodec.h
    Private/Asset/CookedSkeletalNameCodec.cpp
    Private/Asset/CookedMaterialFormat.cpp
    Private/Resource/MaterialSelection.cpp
    Private/Resource/MaterialImportPolicy.cpp
    Private/Resource/MaterialImportDocument.cpp
    Private/Resource/MaterialImportSettings.cpp
    Private/Resource/MaterialImportSettingsJson.cpp
    Private/Resource/GltfMaterialSource.cpp
    Private/Resource/GltfMaterialSourceJson.cpp
    Private/Asset/CookedTextureLoader.cpp
    Private/Asset/CookedTerrainWriter.cpp
    Private/Asset/CookedTerrainLoader.cpp
    Private/Asset/CookedGrassFieldWriter.cpp
    Private/Asset/CookedGrassFieldLoader.cpp
    Private/Asset/CookedFurMaterialWriter.cpp
    Private/Asset/CookedFurMaterialLoader.cpp
    Private/Asset/FurMaterialJson.cpp
    Private/Asset/CookedScatterWriter.cpp
    Private/Asset/CookedScatterLoader.cpp
    Private/Asset/CookedNavLoader.cpp
    Private/Asset/CookedCollisionLoader.cpp
    Private/Asset/CollisionAssetLoader.cpp
    Private/Asset/DerivedDataCache.cpp
    Private/Asset/AssetFileReader.cpp
    Private/Asset/TextAssetReloadTracker.cpp
    Private/Asset/FileChangeWatcher.cpp
    Private/Asset/AssetManifest.cpp
    Private/Asset/AssetProvenance.cpp
    Private/Asset/AssetPath.cpp
    Private/Asset/AssetSystem.cpp
    Private/Asset/PackageIndex.cpp
    Private/Asset/PackageChunks.h
    Private/Asset/PackageChunks.cpp
    Private/Asset/PackageSource.cpp
    Private/Asset/AssetPackageStore.h
    Private/Asset/AssetPackageStore.cpp
    Private/Object/Object.cpp
    Private/Object/UnknownImpl.cpp
    Private/Object/ObjectPropertyOps.cpp
    Private/Object/ObjectHeap.cpp
    Private/Object/ObjectResolver.cpp
    Private/Object/Invocation.cpp
    Private/Object/SchemaProjection.cpp
    Private/Object/ClassRegistry.cpp
    Private/Object/PrefabAsset.cpp
    Private/Object/Resource.cpp
    Private/Object/Entity.cpp
    Private/Object/ResourceRegistry.cpp
    Private/Object/World.cpp
    Private/Particle/ParticleSystem.cpp
    Private/Streaming/CellManifest.cpp
    Private/Streaming/StreamingCell.cpp
    Private/Streaming/StreamingEnvironment.cpp
    Private/Streaming/StreamingPriority.cpp
    Private/Streaming/StreamingSystem.cpp
    Private/Streaming/WorldPayloadHandlers.cpp
    Private/Vegetation/GrassSpecies.cpp
    Private/Vegetation/HabitatModel.cpp
    Private/Vegetation/WorldSimulationClock.cpp
    Private/Vegetation/VegetationState.cpp
    Private/Vegetation/GrassField.cpp
    Private/Vegetation/GrassVegetationApplier.cpp
    Private/Vegetation/GrassFieldAsset.cpp
    Private/Vegetation/TerrainGroundHeightSource.cpp
    Private/Vegetation/Vegetation.cpp
    Private/Vegetation/DrynessMap.cpp
    Private/Vegetation/ProtectionRegion.cpp
    Private/Vegetation/ProtectionRegionSet.cpp
    Private/Vegetation/ProtectionTerrainData.cpp
    Private/Vegetation/TerrainLayerSamples.h
    Private/Vegetation/TrailBaseGrid.cpp
    Private/Vegetation/ProtectionMap.cpp
    Private/Particle/SwordTrailRibbon.cpp
    Private/Particle/DecalPool.cpp
    Private/Particle/VfxSchema.cpp
    Private/Particle/VfxEffectSerialization.cpp
    Private/Particle/FootSplashPlanner.cpp
    Private/Particle/HitEffectEmitter.cpp
    Private/Particle/VfxEffectSystem.cpp
    Private/Particle/DefeatBloodSequence.cpp
    Private/Particle/DefeatBloodPresenter.cpp
    Private/Particle/VanishEffectDefinition.cpp
    Private/Particle/VanishEffect.cpp
    Private/UI/UiColor.cpp
    Private/UI/UiScaleModel.cpp
    Private/UI/UiDrawList.cpp
    Private/UI/UiAtlas.cpp
    Private/UI/UiTextStyles.cpp
    Private/UI/UiFontService.cpp
    Private/UI/UiFade.cpp
    Private/UI/UiHudChannel.cpp
    Private/UI/UiWidgets.cpp
    Private/UI/UiSystem.cpp
    Private/UI/UiFocusNavigator.cpp
    Private/UI/UiScreenStack.cpp
    Private/UI/UiInteraction.cpp
    Private/UI/UiControls.cpp
    Private/UI/UiInputController.cpp
    # Animation
    Private/Animation/AnimationClipResource.cpp
    Private/Animation/SkeletalJointIndex.h
    Private/Animation/SkeletalJointIndex.cpp
    Private/Animation/RigClipAnalysis.cpp
    Private/Animation/SkeletalClipProcessing.cpp
    Private/Animation/ClipOptimizer.cpp
    Private/Animation/ClipOptimizer.h
    Private/Animation/RetargetReport.cpp
    Private/Animation/RetargetReport.h
    Private/Animation/RetargetFootPlanting.cpp
    Private/Animation/RetargetFootPlanting.h
    Private/Animation/SkeletalClipRetarget.cpp
    Private/Animation/SkeletalClipRetarget.h
    Private/Animation/SkeletalClipProcessing.h
    Private/Animation/SkeletalRootMotion.h
    Private/Animation/RigClipAnalysis.h
    Private/Animation/RigV1Types.cpp
    Private/Animation/RigRootFrame.cpp
    Private/Animation/RigRootFrame.h
    Private/Animation/RigBoundClipProof.cpp
    Private/Animation/RigBoundClipProof.h
    Private/Animation/RigV1Types.h
    Private/Animation/ClipBankBinding.cpp
    Private/Animation/ClipBankBinding.h
    Private/Animation/ClipBankRestComparison.h
    Private/Animation/ClipBankRestComparison.cpp
    Private/Animation/RigSplitBinding.h
    Private/Animation/RigSplitBindingTestAccess.h
    Private/Animation/RigSplitBinding.cpp
    Private/Animation/ClipBankBindingTestAccess.h
    Private/Asset/ClipQuantization.h
    Private/Asset/ClipQuantization.cpp
    Private/Asset/CookedClipBankV1.cpp
    Private/Asset/CookedClipBankV1.h
    Private/Asset/RigSplitWire.h
    Private/Asset/RigSplitAllocationTestAccess.h
    Private/Asset/RigSplitAllocationTestAccess.cpp
    Private/Asset/RigSplitWire.cpp
    Private/Asset/CookedSkeletonV1.h
    Private/Asset/CookedSkeletonV1.cpp
    Private/Asset/CookedSkinMeshV1.h
    Private/Asset/CookedSkinMeshV1.cpp
    Private/Resource/RigAuthoring.cpp
    Private/Resource/RigAuthoring.h
    Private/Resource/RigGltfImportCapture.h
    Private/Resource/RigSplitAssetLoader.cpp
    Private/Resource/RigSplitPublicationIdentity.cpp
    Private/Resource/RigSplitPublicationIdentity.h
    Private/Resource/RigSplitAssetLoader.h
    Public/Animation/SkeletalRestPose.h
    Private/Animation/SkeletalJointIndexNative.cpp
    Private/Animation/SkeletalPoseRuntimeBuild.cpp
    Private/Animation/SkeletalPoseBuilder.cpp
    Private/Animation/SkeletalPoseBounds.cpp
    Private/Animation/SkinnedSurfaceAnchor.cpp
    Private/Animation/PoseTypes.cpp
    Private/Animation/PoseOps.cpp
    Private/Animation/AnimParams.cpp
    Private/Animation/ClipMetadata.cpp
    Private/Animation/MotionAnalysis.cpp
    Private/Animation/TwoBoneIK.cpp
    Private/Animation/BodyBalance.cpp
    Private/Animation/FootIKModifier.cpp
    Private/Animation/FootPlantState.cpp
    Private/Animation/Procedural/AngleDistribution.cpp
    Private/Animation/Procedural/Spring.cpp
    Private/Animation/Procedural/PoseModifierConfig.cpp
    Private/Animation/Procedural/BodyLeanModifier.cpp
    Private/Animation/Procedural/SpineWaveModifier.cpp
    Private/Animation/Procedural/LookAtModifier.cpp
    Private/Animation/Procedural/SpringBoneModifier.cpp
    Private/Animation/Procedural/FollowThroughModifier.cpp
    Private/Animation/AnimationEvents.cpp
    Private/Animation/SocketTypes.cpp
    Private/Animation/AnimSync.cpp
    Private/Animation/AnimGraphSync.cpp
    Private/Animation/AnimGraphRootMotion.cpp
    Private/Animation/RootMotionTimeQueue.cpp
    Private/Animation/AnimGraphResource.cpp
    Private/Animation/AnimGraphInstance.cpp
    Private/Component/SocketAttachmentComponent.cpp
    Private/Component/HoldSlotComponent.cpp
    Private/Component/AnimatorComponent.cpp
    Private/Animation/ClipChannelSampler.cpp
    Private/Animation/SkeletalAnimationSampler.cpp
    Private/Animation/SkeletalSplitSampler.cpp
    Private/Animation/SkeletalSplitSampler.h
    Private/Animation/SkeletalSamplingMath.h
    Private/Animation/SkeletalClipSampling.h
    Private/Animation/SkeletalBindRowMath.h
    Private/Animation/SkeletalJointGlobalRowMath.h
    Private/Animation/SkeletalJointMapping.h
    Private/Animation/SkeletalJointMapping.cpp
    Private/Animation/SkeletalCoordinateConversion.h
    Private/Animation/SkeletalCoordinateConversion.cpp
    Private/Animation/SkeletalFloatEnvironment.h
    Private/Animation/SkeletalRotationRetarget.h
    Private/Animation/SkeletalRotationRetarget.cpp
    Private/Animation/SkeletalRotationRetargetMath.h
    Private/Animation/SkeletalRotationRetargetNative.h
    Private/Animation/SkeletalRotationRetargetNative.cpp
    Private/Animation/SkeletalBvhClipTime.h
    Private/Animation/SkeletalBvhClipImport.h
    Private/Animation/SkeletalBvhClipImport.cpp
    Private/Animation/SkeletalRoleProfile.h
    Private/Animation/SkeletalRoleProfile.cpp
    Private/Animation/SkeletalAssetResource.cpp
    Private/Animation/SkeletonResource.cpp
    Private/Text/IdentityPool.cpp
    Private/Text/JsonDocument.cpp
    Private/Text/UnicodeText.h
    Private/Text/JsonUnicodeScalar.h
    Private/Text/Base64.h
    Private/Text/Base64.cpp
    Private/Text/JsonWriter.cpp
    Private/Text/Utf8.cpp
    Private/Text/StringTable.cpp
    Private/Text/TextLayout.cpp
    Private/Text/FontAtlasTextMetrics.cpp
    Private/Logging/Logger.cpp
    Private/Logging/LogTypes.cpp
    Private/Diagnostics/DiagnosticLogRing.cpp
    Private/Diagnostics/LogRingSink.cpp
    Private/Diagnostics/CrashBreadcrumbs.cpp
    Private/Diagnostics/GpuFaultSnapshot.cpp
    Private/Diagnostics/CrashReporter.cpp
    Private/Diagnostics/CrashSession.cpp
    Private/Diagnostics/CrashHandlers.cpp
    Private/Diagnostics/DebugCrash.cpp
    Private/Debug/DebugLabelQueue.cpp
    Private/Debug/DebugOutput.cpp
    Private/Debug/DebugVisDraw.cpp
    Private/Debug/DebugVisFlags.cpp
    Private/Debug/EngineChecks.cpp
    Private/Debug/Stats.cpp
    Private/Debug/FrameTimeline.cpp
    Private/Debug/ChromeTraceWriter.cpp
    Private/Debug/FrameStatsHistory.cpp
    Private/Debug/HitchDetector.cpp
    Private/Debug/PerfBudget.cpp
    Private/Debug/StartupProfile.cpp
    Private/Debug/TuningRegistry.cpp
    Private/Ecs/EcsCommandBuffer.cpp
    Private/Ecs/EcsScheduler.cpp
    Private/Ecs/EcsTypes.cpp
    Private/Ecs/EcsWorld.cpp
    Private/EngineGlobals/MemoryOverrides.cpp
    Private/Platform/Windows/WindowsApplication.cpp
    Private/Platform/Windows/XInputStateConversion.h
    Private/Platform/Windows/IXInputApi.h
    Private/Platform/Windows/XInputPollingState.h
    Private/Platform/Windows/XInputVibrationState.h
    Private/Platform/Windows/XInputDevice.h
    Private/Platform/Windows/XInputDevice.cpp
    Private/Platform/Windows/WindowsXInputApi.cpp
    Private/Platform/Windows/WindowsPlatformApplicationFactory.cpp
    Private/Platform/Windows/WindowsWindow.cpp
    Private/Platform/Windows/WindowsEntryPoint.cpp
    Private/Platform/Windows/WindowsPlatformProcess.cpp
    Private/Platform/Windows/WindowsPlatformPaths.cpp
    Private/Platform/RuntimePaths.cpp
    Private/Platform/Windows/WindowsPlatformFile.cpp
    Private/Platform/Windows/WindowsPlatformString.cpp
    Private/Platform/Windows/WindowsPlatformConsole.cpp
    Private/Platform/Windows/WindowsPlatformCrash.cpp
    Private/Platform/Windows/WindowsPlatformGraphics.cpp
    Private/Platform/Windows/WindowsPlatformDialog.cpp
    Private/Boot/AppLauncher.cpp
    Private/Engine/Engine.cpp
    Private/Engine/NorvesEngine.cpp
    Private/Engine/SkeletalAssetSession.cpp
    Private/Engine/FixedStepScheduler.cpp
    Private/Engine/FramePacer.cpp
    Private/Engine/FramePacer.h
    Private/Engine/TimeScaleMath.cpp
    Private/Engine/TimeScaleMath.h
    Private/Engine/DisplaySettingsPolicy.h
    Private/Engine/TimeScaleFadeMath.cpp
    Private/Engine/TimeScaleFadeMath.h
    Private/Engine/TimeSystem.cpp
    Public/Engine/TimeSystem.h
    Private/Engine/SimulationPauseState.cpp
    Public/Engine/SimulationPauseState.h
    Public/Engine/FixedStepFrameTiming.h
    Public/Engine/TimeChannels.h
    Private/Scripting/AngelScriptBindingRegistry.h
    Private/Scripting/AngelScriptBindingRegistry.cpp
    Private/Scripting/AngelScriptEngineOwner.cpp
    Private/Scripting/ScriptSourceTracker.h
    Private/Scripting/ScriptSourceTracker.cpp
    Private/Scripting/ScriptExecutionWatch.h
    Private/Scripting/ScriptExecutionWatch.cpp
    Private/Scripting/ScriptCoroutine.h
    Private/Scripting/ScriptCoroutine.cpp
    Private/Scripting/ScriptModuleCache.h
    Private/Scripting/ScriptModuleCache.cpp
    Private/Scripting/ScriptReloadState.h
    Private/Scripting/ScriptReloadState.cpp
    Private/Scripting/ScriptRuntime.cpp
    Private/Scripting/Bindings/ScriptMathTypes.h
    Private/Scripting/Bindings/ScriptBindingContext.h
    Private/Scripting/Bindings/ScriptBindingContext.cpp
    Private/Scripting/Bindings/ScriptBindingsMath.cpp
    Private/Scripting/Bindings/ScriptBindingsCore.cpp
    Private/Scripting/Bindings/ScriptBindingsEntity.cpp
    Private/Scripting/Bindings/ScriptBindingsInput.cpp
    Private/Scripting/Bindings/ScriptBindingsQuery.cpp
    Private/Component/ScriptComponent.cpp
    Private/Engine/ApplicationProcessor.cpp
    # Scene
    Private/Scene/AcousticDistance.cpp
    Private/Scene/AcousticTransmission.cpp
    Private/Scene/SceneQuery.cpp
    Private/Scene/LevelSnap.cpp
    Private/Scene/PhysicsLayerTable.cpp
    Private/Scene/SurfaceRegistry.cpp
    Private/Scene/TerrainSurfaceProvider.cpp
    Private/Scene/RenderTransformHistory.cpp
    Private/Scene/SceneSerializer.cpp
    Private/Scene/MapTransform.cpp
    Private/Scene/MapCapturePlan.cpp
    # GameMode
    Private/GameMode/GameModeScope.cpp
    Private/GameMode/GameModeStateMachine.cpp
    # Rendering
    Private/Rendering/GpuParticle/GpuParticleSpawnPlanner.cpp
    Private/Rendering/GpuParticle/GpuParticleEmitterAllocator.cpp
    Private/Rendering/GpuParticle/GpuParticleSimulationPass.cpp
    Private/Rendering/GpuParticle/GpuParticleDrawPass.cpp
    Private/Rendering/Screen.cpp
    Private/Rendering/View.cpp
    Private/Rendering/CanvasView.cpp
    Private/Rendering/Viewport.cpp
    Private/Rendering/CameraViewConstants.cpp
    Private/Rendering/PostProcessProfile.cpp
    Private/Rendering/PostProcessProfileJson.cpp
    Private/Rendering/CameraPicking.cpp
    Private/Rendering/SceneView.cpp
    Private/Rendering/RenderExtension/RenderExtensionRegistry.cpp
    Private/Rendering/RenderExtension/RenderExtensionShadowCaster.cpp
    Private/Rendering/RenderExtension/RenderExtensionData.cpp
    Private/Rendering/RenderExtension/RenderExtensionHelpers.cpp
    Private/Rendering/InstanceBufferRing.cpp
    Private/Rendering/DynamicBufferRing.cpp
    Private/Rendering/DrawCommand.cpp
    Private/Rendering/DebugDrawQueue.cpp
    Private/Rendering/DebugDrawPass.cpp
    Private/Rendering/FoliageMesh.cpp
    Private/Rendering/DecalPass.cpp
    Private/Rendering/DistortionPass.cpp
    Private/Rendering/FoliagePass.cpp
    Private/Rendering/ImpostorGBufferPass.cpp
    Private/Rendering/GBufferOverlayTargets.cpp
    Private/Rendering/GrassPass.cpp
    Private/Rendering/GrassBladeMesh.cpp
    Private/Rendering/WorldFieldPass.cpp
    Private/Rendering/WorldFieldTypes.cpp
    Private/Rendering/GrassGenerateReference.cpp
    Private/Rendering/GrassFieldGpuWindow.cpp
    Private/Rendering/GrassTileSelector.cpp
    Private/Rendering/GrassPathTracingCards.h
    Private/Rendering/GrassPathTracingCards.cpp
    Private/Rendering/RenderingCoordinator.cpp
    Private/Rendering/RenderingCoordinatorDiagnostics.cpp
    Private/Rendering/FrameCaptureReadbackHelper.h
    Private/Rendering/ShaderSourceExpander.h
    Private/Rendering/ShaderBinaryCache.h
    Private/Rendering/FrameCaptureReadbackHelper.cpp
    Private/Rendering/FrameCaptureHdrWriter.cpp
    Private/Rendering/AovExport.cpp
    Private/Rendering/CaptureSession.cpp
    Private/Rendering/FlashRiskAnalyzer.cpp
    Private/Rendering/FrameCaptureThumbnailEncoder.cpp
    Private/Rendering/RenderGraph/RenderGraph.cpp
    Private/Rendering/RenderGraph/RenderGraphBuilder.cpp
    Private/Rendering/RenderGraph/RenderGraphDump.cpp
    Private/Rendering/RenderGraph/LegacyViewPassAdapter.cpp
    Private/Rendering/RenderThread.cpp
    Private/Rendering/RenderFrameExecutor.cpp
    Private/Rendering/CompositePass.cpp
    Private/Rendering/PresentationPass.cpp
    Private/Rendering/PresentationComposer.cpp
    Private/Rendering/PersistentResourceCache.cpp
    Private/Rendering/SceneRenderer.cpp
    Private/Rendering/RenderWorld.cpp
    Private/Rendering/SharedResourceRegistry.cpp
    Private/Rendering/RenderResources.cpp
    Private/Rendering/ImpostorBake.cpp
    Private/Rendering/LayerImpostorAsset.cpp
    Private/Rendering/ImpostorMath.cpp
    Private/Rendering/TextureAssetRuntime.cpp
    Private/Rendering/SkinnedMeshGpuStore.cpp
    Private/Rendering/SkinnedMeshTypes.cpp
    Private/Rendering/SkinnedDrawCommands.cpp
    Private/Rendering/SkinnedLodSelection.cpp
    Private/Rendering/SunShadowParameters.cpp
    Public/Rendering/SkinnedLodSelection.h
    Public/Rendering/SunShadowParameters.h
    Private/Rendering/SkinnedDrawCommands.h
    Private/Rendering/MegaGeometryResourceStore.cpp
    Private/Rendering/ProceduralMeshGpuStore.cpp
    Private/Rendering/RenderMaterialStore.cpp
    Private/Rendering/FurGBufferEncoding.h
    Private/Rendering/FurGBufferEncoding.cpp
    Private/Rendering/FurMaterialGpu.cpp
    Private/Rendering/FurMaterialAsset.cpp
    Private/Rendering/FurPathTracingMaterial.h
    Private/Rendering/FurPathTracingMaterial.cpp
    Private/Rendering/FurCoatDynamics.cpp
    Private/Rendering/CoatWetness.cpp
    Private/Rendering/CoatDroplets.cpp
    Private/Rendering/FurShellLod.cpp
    Private/Rendering/GpuResourceStore.cpp
    Private/Rendering/TextureAsyncLoadQueue.cpp
    Private/Rendering/TextureAssetLoader.cpp
    Private/Rendering/TextureHandleCache.cpp
    Private/Rendering/TextureAssetResolver.cpp
    Private/Rendering/TextureUploadProfile.cpp
    Private/Rendering/CookedTextureUpload.cpp
    Private/Rendering/DynamicUniformAllocator.cpp
    Private/Rendering/PostProcessStack.cpp
    Private/Rendering/GBufferPass.cpp
    Private/Rendering/HeroSilhouettePass.cpp
    Private/Rendering/HighlightMaskPass.cpp
    Private/Rendering/HighlightOutlinePass.cpp
    Private/Rendering/GBufferProgramOverlayPass.cpp
    Private/Rendering/GBufferProgramRegistry.cpp
    Private/Rendering/SkyAtmosphere.cpp
    Private/Rendering/ViewClearance.cpp
    Private/Rendering/SkySunLight.cpp
    Private/Rendering/VolumetricFog.cpp
    Private/Rendering/CloudShadow.cpp
    Private/Rendering/HeightFogGpuParams.cpp
    Private/Rendering/Wind.cpp
    Private/Rendering/RainModel.cpp
    Private/Rendering/EnvironmentParameters.cpp
    Private/Environment/EnvironmentState.cpp
    Private/Environment/EnvironmentSystem.cpp
    Private/Environment/EnvironmentDataFile.h
    Private/Environment/EnvironmentDataFile.cpp
    Private/Environment/RainSplashBudget.cpp
    Private/Environment/SunPath.cpp
    Private/Environment/WeatherSchedule.cpp
    Private/Rendering/EnvironmentGpuParams.cpp
    Private/Rendering/PuddleSurfaceParams.h
    Private/Rendering/SkyOcclusion.cpp
    Private/Rendering/SkyOcclusionMapPass.cpp
    Private/Rendering/OverheadHeightMapPass.cpp
    Private/Rendering/SkyOcclusionReference.h
    Private/Rendering/SkyOcclusionReference.cpp
    Private/Rendering/OverheadHeightMapMath.h
    Private/Rendering/OverheadHeightMapMath.cpp
    Private/Rendering/DDGIVolume.cpp
    Private/Rendering/PathTracingExrOutput.cpp
    Private/Rendering/ExrImageWriter.cpp
    Private/Rendering/PngWriter16.cpp
    Private/Rendering/DDGIProbePass.cpp
    Private/Rendering/VolumetricsPass.cpp
    Private/Rendering/RainCurtainPass.cpp
    Private/Rendering/ScentTrailPass.cpp
    Private/Rendering/SkyAtmospherePass.cpp
    Private/Rendering/IblGeneration.h
    Private/Rendering/IblGeneration.cpp
    Private/Rendering/SkyAtmosphereSourceCache.h
    Private/Rendering/SkyAtmosphereSourceCache.cpp
    Private/Rendering/SkyKeyframeWindow.h
    Private/Rendering/SkyKeyframeWindow.cpp
    Private/Rendering/DirectionalShadowLightMatrices.cpp
    Private/Rendering/CascadedShadowLightMatrices.cpp
    Private/Rendering/ShadowMapPass.cpp
    Private/Rendering/ShadowCasterCollection.cpp
    Private/Rendering/LightingPass.cpp
    Private/Rendering/WetSurface.cpp
    Private/Rendering/DfgLut.cpp
    Private/Rendering/EnvironmentMapSource.cpp
    Private/Rendering/RayTracingShadowPass.cpp
    Private/Rendering/RayTracingBlasBudget.h
    Private/Rendering/RayTracingBlasBudget.cpp
    Private/Rendering/ToneMappingPass.cpp
    Private/Rendering/AcesOutputLut.cpp
    Private/Rendering/VignettePass.cpp
    Private/Rendering/LetterboxPass.cpp
    Private/Rendering/LetterboxPassGpuTypes.h
    Private/Rendering/BloomPass.cpp
    Private/Rendering/SSAOPass.cpp
    Private/Rendering/QualityManager.cpp
    Private/Rendering/DynamicResolutionController.cpp
    Private/Rendering/FXAAPass.cpp
    Private/Rendering/UpscalePass.cpp
    Private/Rendering/SSRPass.cpp
    Private/Rendering/ForwardPass.cpp
    Private/Rendering/RibbonTrailRenderer.cpp
    Private/Rendering/ShaderManager.cpp
    Private/Rendering/ShaderSourceExpander.cpp
    Private/Rendering/ShaderBinaryCache.cpp
    Private/Rendering/ShaderReloadSet.h
    Private/Rendering/ShaderReloadSet.cpp
    Private/Rendering/NeuralMaterialResource.cpp
    Private/Rendering/NeuralMaterialDecoder.cpp
    Private/Rendering/NeuralMaterialDecodePass.cpp
    # MegaGeometry
    Private/Rendering/MegaGeometry/MeshClusterizer.cpp
    Private/Rendering/MegaGeometry/MeshSimplifier.cpp
    Private/Rendering/MegaGeometry/CookedMeshPageSource.cpp
    Private/Rendering/MegaGeometry/ClusterGroupBuilder.cpp
    Private/Rendering/MegaGeometry/LODHierarchyBuilder.cpp
    # 地形
    Private/Rendering/Terrain/TerrainHeightField.cpp
    Private/Rendering/Terrain/TerrainHeightFieldQuery.cpp
    Private/Rendering/Terrain/TerrainMaterialDesc.cpp
    Private/Rendering/Terrain/TerrainHeightFieldGrid.h
    Private/Rendering/Terrain/TerrainSystem.cpp
    Private/Rendering/Terrain/TerrainPlacementGround.cpp
    Private/Scatter/ScatterSystem.cpp
    Private/Rendering/MegaGeometryPass.cpp
    Private/Rendering/HiZPyramidPass.cpp
    Private/Rendering/SkinningComputePass.cpp
    Private/Rendering/SkinnedRtStore.h
    Private/Rendering/SkinnedRtStore.cpp
    Private/Rendering/MaterialTileClassifyPass.cpp
    Private/Rendering/ShadowProbePass.cpp
    Private/Rendering/VirtualShadowMapPass.cpp
    Private/Rendering/VirtualShadowMapPages.cpp
    Private/Rendering/VirtualShadowMapRaster.cpp
    Private/Rendering/VirtualShadowMapClipmap.cpp
    Private/Rendering/VirtualShadowMapPointLights.cpp
    Private/Rendering/VirtualShadowMapSample.cpp
    Private/Rendering/VisibilityRasterPass.cpp
    Private/Rendering/VisibilitySwRaster.cpp
    Private/Rendering/ObjectIdExportPass.h
    Private/Rendering/ObjectIdExportPass.cpp
    Private/Rendering/GBufferDebugPass.h
    Private/Rendering/GBufferDebugPass.cpp
    Private/Rendering/DebugOverlayPass.h
    Private/Rendering/DebugOverlayPass.cpp
    Private/Rendering/VisibilityResolvePass.cpp
    Private/Rendering/VisibilityMaterialTable.cpp
    # Engine
    Private/Engine/AssetRegistry.cpp
    # Resource
    Private/Resource/MeshResource.cpp
    Private/Resource/MaterialResource.cpp
    Private/Resource/GLTFAnalyzer.cpp
    Private/Resource/SkeletalGltfDecode.cpp
    Private/Resource/SkeletalInfluenceAttributes.h
    Private/Resource/SkeletalInfluenceAttributes.cpp
    Private/Resource/SkeletalInfluenceReduction.h
    Private/Resource/SkeletalInfluenceReduction.cpp
    Private/Resource/SkeletalImportPolicy.h
    Private/Resource/SkeletalImportPolicy.cpp
    Private/Resource/SkeletalSubmeshLayout.h
    Private/Resource/SkeletalSubmeshBounds.h
    Private/Resource/SkeletalSubmeshLayout.cpp
    Private/Resource/SkeletalDrawRange.cpp
    Private/Resource/SkeletalDrawRange.h
    Private/Resource/SkeletalCubicBounds.h
    Private/Resource/SkeletalCubicBounds.cpp
    Private/Resource/SkeletalCubicBake.h
    Private/Resource/SkeletalCubicBake.cpp
    Private/Resource/GltfAccessorRange.h
    Private/Resource/ImportTransform.h
    Private/Resource/ImportTransform.cpp
    Private/Resource/GltfNodeTransform.h
    Private/Resource/GltfNodeTransform.cpp
    Private/Resource/ImportSettingsFile.h
    Private/Resource/ImportSettingsFile.cpp
    Private/Resource/ImportSettingsHash.h
    Private/Resource/ImportSettingsHash.cpp
    Private/Resource/AudioImportSettings.h
    Private/Resource/CollisionImportSettings.h
    Private/Resource/ImportSettings.h
    Private/Resource/ImportSettings.cpp
    Private/Resource/ImportSettingsJson.cpp
    Private/Resource/GltfDocumentProfile.h
    Private/Resource/GltfDocumentProfile.cpp
    Private/Resource/GltfContainer.h
    Private/Resource/GltfContainer.cpp
    Private/Resource/GltfBufferSource.h
    Private/Resource/GltfBufferSource.cpp
    Private/Resource/BvhDecode.h
    Private/Resource/BvhEvaluate.h
    Private/Resource/BvhRotationSource.h
    Private/Resource/BvhEvaluate.cpp
    Private/Resource/BvhDecode.cpp
    Private/Resource/GltfBufferSet.h
    Private/Resource/GltfBufferSet.cpp
    Private/Resource/GltfNativePath.h
    Private/Resource/GltfBufferFile.h
    Private/Resource/GltfBufferFile.cpp
    Private/Resource/GltfBufferJson.h
    Private/Resource/GltfImageSource.h
    Private/Resource/GltfImageSource.cpp
    Private/Resource/GltfBufferJson.cpp
    Private/Resource/SkinnedMeshResource.cpp
    Private/Resource/FontAtlas.cpp
    Private/Resource/InputGlyphSet.cpp
    Private/Resource/FontFaceCache.cpp
    Private/Resource/ModelAssetLoader.cpp
    Private/Resource/SkeletalAssetLoader.cpp
    Private/Resource/SkeletalAssetPublication.cpp
    Private/Resource/SkeletalAssetRuntime.cpp
    Private/Resource/ModelAssetRuntime.cpp
    Private/Resource/ModelAsyncLoadQueue.cpp
    Private/Resource/ModelHandleCache.cpp
    Private/Resource/ModelAssetResolver.cpp
    Private/Rendering/ConstantMaterialTextureCache.cpp
    Private/Resource/ImportedOpaqueRuntime.cpp
    Private/Resource/SkinnedMaterialBuilder.h
    Private/Resource/SkinnedMaterialBuilder.cpp
    Private/Resource/ModelMaterialStaging.cpp
    Private/Resource/ModelStaging.cpp
    Private/Resource/VertexTangentGeneration.cpp
    # Component
    Private/Component/Component.cpp
    Private/Component/WorldFieldInteractorComponent.cpp
    Private/Component/BoardComponent.cpp
    Private/Component/SpringArmComponent.cpp
    Private/Component/ViewClearanceComponent.cpp
    Private/Component/GhostPoseComponent.cpp
    Private/Component/SkyOccluderComponent.cpp
    Private/Component/HighlightComponent.cpp
    Private/Component/LocalFogVolumeComponent.cpp
    Private/Component/TextComponent.cpp
    Private/Component/InputPromptComponent.cpp
    Private/Component/BillboardComponent.cpp
    Private/Component/ImpostorComponent.cpp
    Private/Component/MeshComponent.cpp
    Private/Component/SkinnedMeshComponent.cpp
    Private/Component/MegaGeometryComponent.cpp
    Private/Component/TerrainComponent.cpp
    Private/Component/GrassFieldComponent.cpp
    Private/Component/WitherSourceComponent.cpp
    Private/Component/ProtectionRegionComponent.cpp
    Private/Component/FootSplashComponent.cpp
    Private/Component/GroundContactComponent.cpp
    Private/Component/FurCoatComponent.cpp
    Private/Component/ParticleEmitterComponent.cpp
    Private/Component/MegaGeometryScatterComponent.cpp
    Private/Component/LightComponent.cpp
    Private/Component/DirectionalLightComponent.cpp
    Private/Component/PointLightComponent.cpp
    Private/Component/SpotLightComponent.cpp
    Private/Component/CameraComponent.cpp
    # Thread
    Private/Thread/ConditionVariable.cpp
    Private/Thread/Fiber.cpp
    Private/Thread/FrameAsyncQueue.cpp
    Private/Thread/JobSystem.cpp
    Private/Thread/Mutex.cpp
    Private/Thread/ReadWriteLock.cpp
    Private/Thread/Task.cpp
    Private/Thread/Thread.cpp
    Private/Thread/WorkStealingQueue.cpp
    # RHI
    Private/RHI/DeviceSelectionPolicy.cpp
    Private/RHI/RHIDeviceFactory.cpp
    # RHI Vulkan
    Private/RHI/Vulkan/VulkanBuffer.cpp
    Private/RHI/Vulkan/VulkanCommandList.cpp
    Private/RHI/Vulkan/VulkanDescriptorSet.cpp
    Private/RHI/Vulkan/VulkanDevice.cpp
    Private/RHI/Vulkan/VulkanDeviceDiagnostics.cpp
    Private/RHI/Vulkan/VulkanFormatTable.h
    Private/RHI/Vulkan/VulkanFramebuffer.cpp
    Private/RHI/Vulkan/VulkanGPUResourceAllocator.cpp
    Private/RHI/Vulkan/VulkanPipeline.cpp
    Private/RHI/Vulkan/VulkanRenderPass.cpp
    Private/RHI/Vulkan/VulkanSampler.cpp
    Private/RHI/Vulkan/VulkanShader.cpp
    Private/RHI/Vulkan/VulkanShaderCompiler.cpp
    Private/RHI/Vulkan/VulkanSlangCompiler.cpp
    Private/RHI/Vulkan/VulkanSwapChain.cpp
    Private/RHI/Vulkan/VulkanTexture.cpp
    Private/RHI/TransientResourcePool.cpp
    # Memory
    Private/Memory/FrameAllocator.cpp
    Private/Memory/GlobalAllocator.cpp
    Private/Memory/MemorySystem.cpp
    Private/Memory/StackAllocator.cpp
    Private/Memory/ThreadLocalCache.cpp
    # Input
    Private/Input/InputState.cpp
    Private/Input/InputBindingSet.cpp
    Private/Input/InputBindingJson.cpp
    Private/Input/InputBindingPersistence.cpp
    Private/Input/InputReplayFile.cpp
    Private/Input/InputRecorder.cpp
    Private/Input/InputReplayPlayer.cpp
    Private/Input/StateTraceWriter.cpp
    Private/Input/InputReplaySession.cpp
    Private/Input/WorkingDirectoryInputBindingStore.cpp
    Private/Input/SettingsInputBindingStore.cpp
    Private/Input/InputMapper.cpp
    Private/Input/InputGlyphResolver.cpp
    Private/Input/InputRebindCaptureManager.cpp
    Private/Input/InputDebugOverlayController.cpp
    Private/Input/InputSystem.cpp
    Private/Input/HapticsService.cpp
    Private/Input/HapticsJson.cpp
    Private/Input/InputRouter.cpp
    Private/Input/MayaCameraController.cpp
    Private/Input/FreeFlyCameraController.cpp
    Private/Input/CameraPath.cpp
    Private/Input/LightController.cpp
    # Random
    Private/Random/Random.cpp
    Private/Random/RandomDistributions.cpp
    Private/Random/RandomUtility.cpp
    Private/Random/RandomStream.cpp
    Private/Random/RandomStreamRegistry.cpp
    Private/Random/RandomHash.cpp
    # FileStream
    Private/FileStream/FileStream.cpp
    Private/FileStream/AsyncFileStream.cpp
    Private/FileStream/Package.cpp
    # Module
    Private/Module/ModuleRegistry.cpp
    # ThirdParty
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/stb/stb_image_impl.cpp
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/stb/stb_image_write_impl.cpp
)

set(PUBLIC_HEADERS
    Public/CoreModule.h
    Public/Save/GameStateStore.h
    Public/Save/SaveContainer.h
    Public/Save/SaveMigration.h
    Public/Save/SaveService.h
    Public/Save/SaveSlotStore.h
    Public/Save/SettingsStore.h
    Public/Asset/AssetBinding.h
    Public/Asset/AssetBlob.h
    Public/Asset/CookedAudioFormat.h
    Public/Asset/CookedVideoFormat.h
    Public/Asset/CookedEnvironmentFormat.h
    Public/Asset/CookedMeshFormat.h
    Public/Asset/CookedSkeletalFormat.h
    Public/Asset/CookedMaterialFormat.h
    Public/Asset/CookedSkeletalWireFormat.h
    Public/Asset/CookedTextureFormat.h
    Public/Asset/ShaderBundleFormat.h
    Public/Asset/CookedTerrainFormat.h
    Public/Asset/CookedGrassFieldFormat.h
    Public/Asset/CookedFurMaterialFormat.h
    Public/Asset/CookedScatterFormat.h
    Public/Asset/CookedCollisionFormat.h
    Public/Asset/CollisionAsset.h
    Public/Asset/DerivedDataCache.h
    Public/Asset/AssetFileReader.h
    Public/Asset/TextAssetReloadTracker.h
    Public/Asset/FileChangeWatcher.h
    Public/Asset/AssetManifest.h
    Public/Asset/AssetProvenance.h
    Public/Asset/AssetPackageFormat.h
    Public/Asset/AssetReadRequest.h
    Public/Asset/AssetResolveResult.h
    Public/Asset/AssetSystem.h
    Public/Asset/PackageIndex.h
    Public/Asset/PackageSource.h
    Public/Asset/AssetPath.h
    Public/Asset/AssetRef.h
    Public/Object/Object.h
    Public/Text/IdentityPool.h
    Public/Text/JsonDocument.h
    Public/Text/JsonWriter.h
    Public/Text/Utf8.h
    Public/Text/StringTable.h
    Public/Text/TextMetrics.h
    Public/Text/FontAtlasTextMetrics.h
    Public/Text/TextLayout.h
    Public/Container/Containers.h
    Public/Container/PointerTypes.h
    Public/Container/VariableArray.h
    Public/Container/FixedArray.h
    Public/Container/List.h
    Public/Container/Map.h
    Public/Container/Set.h
    Public/Container/UnorderedMap.h
    Public/Container/UnorderedSet.h
    Public/Container/String.h
    Public/Container/StringView.h
    Public/Container/Span.h
    Public/Container/Deque.h
    Public/Container/Queue.h
    Public/Logging/LoggingModule.h
    Public/Logging/Logger.h
    Public/Logging/LogMacros.h
    Public/Diagnostics/DiagnosticLogRing.h
    Public/Diagnostics/LogRingSink.h
    Public/Diagnostics/CrashBreadcrumbs.h
    Public/Diagnostics/GpuFaultSnapshot.h
    Public/Diagnostics/CrashReporter.h
    Public/Diagnostics/CrashSession.h
    Public/Diagnostics/CrashHandlers.h
    Public/Diagnostics/DebugCrash.h
    Public/Debug/DebugConfig.h
    Public/Debug/DebugLabelQueue.h
    Public/Debug/DebugOutput.h
    Public/Debug/DebugVisDraw.h
    Public/Debug/DebugVisFlags.h
    Public/Debug/EngineChecks.h
    Public/Debug/Stats.h
    Public/Debug/FrameTimeline.h
    Public/Debug/ChromeTraceWriter.h
    Public/Debug/FrameStatsHistory.h
    Public/Debug/HitchDetector.h
    Public/Debug/PerfBudget.h
    Public/Debug/StartupProfile.h
    Public/Debug/TuningRegistry.h
    Public/Ecs/EcsCommandBuffer.h
    Public/Ecs/EcsScheduler.h
    Public/Ecs/EcsTypes.h
    Public/Ecs/EcsWorld.h
    Public/EngineGlobals/MemoryOverrides.h
    Public/Platform/NativeWindowHandle.h
    Public/Platform/PlatformGraphics.h
    Public/Platform/PlatformApplicationFactory.h
    Public/Platform/PlatformInputDevices.h
    Public/Platform/PlatformProcess.h
    Public/Platform/PlatformPaths.h
    Public/Platform/RuntimePaths.h
    Public/Platform/PlatformFile.h
    Public/Platform/PlatformString.h
    Public/Platform/PlatformConsole.h
    Public/Platform/PlatformCrash.h
    Public/Platform/PlatformDialog.h
    Public/Boot/AppLauncher.h
    Public/Boot/BootConfig.h
    Public/Boot/EntryPoint.h
    Public/Application/IApplicationHandler.h
    Public/Application/CursorMode.h
    Public/Application/ApplicationHandlerBase.h
    Public/Engine/Engine.h
    Public/Engine/DisplaySettings.h
    Public/Engine/FatalErrorInfo.h
    Public/Particle/ParticleSystem.h
    Public/Streaming/StreamingTypes.h
    Public/Streaming/ITerrainTileSite.h
    Public/Streaming/StreamingBudget.h
    Public/Streaming/IStreamingPayloadHandler.h
    Public/Streaming/IStreamingEnvironment.h
    Public/Streaming/CellManifest.h
    Public/Streaming/StreamingCell.h
    Public/Streaming/StreamingPriority.h
    Public/Streaming/StreamingSystem.h
    Public/Streaming/WorldPayloadHandlers.h
    Public/Vegetation/GrassSpecies.h
    Public/Vegetation/HabitatModel.h
    Public/Vegetation/WorldSimulationClock.h
    Public/Vegetation/VegetationState.h
    Public/Vegetation/GrassField.h
    Public/Vegetation/GrassVegetationApplier.h
    Public/Vegetation/GrassFieldAsset.h
    Public/Vegetation/TerrainGroundHeightSource.h
    Public/Vegetation/Vegetation.h
    Public/Vegetation/DrynessMap.h
    Public/Vegetation/ProtectionRegion.h
    Public/Vegetation/ProtectionRegionSet.h
    Public/Vegetation/ProtectionTerrainData.h
    Public/Vegetation/TrailBaseGrid.h
    Public/Vegetation/ProtectionMap.h
    Public/Vegetation/GroundHeightSource.h
    Public/Rendering/GrassFieldRenderData.h
    Public/Particle/SwordTrailRibbon.h
    Public/Particle/DecalPool.h
    Public/Particle/VfxEffectTypes.h
    Public/Particle/VfxSchema.h
    Public/Particle/VfxEffectSerialization.h
    Public/Particle/FootSplashPlanner.h
    Public/Particle/HitEffectEmitter.h
    Public/Particle/VfxEffectSystem.h
    Public/Particle/VfxSimulationMath.h
    Public/Particle/DefeatBloodSequence.h
    Public/Particle/DefeatBloodPresenter.h
    Public/Particle/VanishEffectDefinition.h
    Public/Particle/VanishEffect.h
    Public/UI/UiTypes.h
    Public/UI/UiColor.h
    Public/UI/UiScaleModel.h
    Public/UI/UiDrawList.h
    Public/UI/UiAtlas.h
    Public/UI/UiTextStyles.h
    Public/UI/UiFontService.h
    Public/UI/UiFade.h
    Public/UI/UiHudChannel.h
    Public/UI/UiWidgets.h
    Public/UI/UiSystem.h
    Public/UI/UiInputTypes.h
    Public/UI/UiFocusNavigator.h
    Public/UI/IUiHost.h
    Public/UI/UiScreen.h
    Public/UI/UiScreenStack.h
    Public/UI/UiInteraction.h
    Public/UI/UiControls.h
    Public/UI/UiInputController.h
    Public/Engine/ApplicationProcessor.h
    Public/Engine/FixedStepSettings.h
    # Animation
    Public/Animation/AnimationClipResource.h
    Public/Animation/GhostPoseSet.h
    Public/Animation/SkeletalAnimationSampler.h
    Public/Animation/SkeletalAssetResource.h
    Public/Animation/SkeletalAssetRuntime.h
    Public/Animation/RigBindingTypes.h
    Public/Animation/RigSplitAssetRequest.h
    Public/Animation/SkeletonResource.h
    Public/Animation/PoseOps.h
    Public/Animation/AnimParams.h
    Public/Animation/AnimGraphResource.h
    Public/Animation/AnimGraphInstance.h
    Public/Animation/ClipMetadata.h
    Public/Animation/ClipPlayback.h
    Public/Animation/SocketTypes.h
    Public/Animation/AnimSync.h
    Public/Animation/AnimationEvents.h
    Public/Animation/RootMotion.h
    Public/Animation/RootMotionTimeQueue.h
    Public/Animation/MotionAnalysis.h
    Public/Animation/TwoBoneIK.h
    Public/Animation/BodyBalance.h
    Public/Animation/FootIKModifier.h
    Public/Animation/FootPlantState.h
    Public/Animation/SkinnedSurfaceAnchor.h
    Public/Animation/Procedural/AngleDistribution.h
    Public/Animation/Procedural/Spring.h
    Public/Animation/Procedural/PoseModifierConfig.h
    Public/Animation/Procedural/BodyLeanModifier.h
    Public/Animation/Procedural/SpineWaveModifier.h
    Public/Animation/Procedural/LookAtModifier.h
    Public/Animation/Procedural/SpringBoneModifier.h
    Public/Animation/Procedural/FollowThroughModifier.h
    Public/Animation/PoseModifier.h
    Public/Component/SocketAttachmentComponent.h
    Public/Component/HoldSlotComponent.h
    Public/Component/AnimatorComponent.h
    # Scene
    Public/Scene/AcousticDistance.h
    Public/Scene/AcousticTransmission.h
    Public/Scene/SceneQuery.h
    Public/Scene/LevelSnap.h
    Public/Scene/RenderTransformHistory.h
    Public/Scene/PhysicsQueryTypes.h
    Public/Scene/SurfaceTypes.h
    Public/Scene/PhysicsHandles.h
    Public/Scene/PhysicsLayerTable.h
    Public/Scene/SurfaceRegistry.h
    Public/Scene/TerrainSurfaceProvider.h
    Public/Scene/SceneSerializer.h
    Public/Scene/MapTransform.h
    Public/Scene/MapCapturePlan.h
    # Module
    Public/Module/ModuleExport.h
    Public/Module/IModule.h
    Public/Module/IRenderModule.h
    Public/Module/ModuleRegistry.h
    # GameMode
    Public/GameMode/IStateMachine.h
    Public/GameMode/IGameMode.h
    Public/GameMode/ISubRoutine.h
    Public/GameMode/TGameMode.h
    Public/GameMode/GameModeId.h
    Public/GameMode/GameModeParams.h
    Public/GameMode/GameModeTransition.h
    Public/GameMode/IGameModeController.h
    Public/GameMode/GameModeScope.h
    Public/GameMode/GameModeContext.h
    Public/GameMode/GameModeRegistry.h
    Public/GameMode/GameModeStateMachine.h
    # Rendering
    Public/Rendering/RenderTypes.h
    Public/Rendering/GpuResourceTypes.h
    Public/Rendering/GpuParticle/GpuParticleTypes.h
    Public/Rendering/GpuParticle/GpuParticleFrame.h
    Public/Rendering/GpuParticle/GpuParticleSimulationPass.h
    Public/Rendering/GpuParticle/GpuParticleDrawPass.h
    Public/Rendering/GpuParticle/GpuParticleDraw.h
    Public/Rendering/TextureAssetTypes.h
    Public/Rendering/TextureAsyncTypes.h
    Public/Rendering/VertexLayout.h
    Public/Rendering/MeshTypes.h
    Public/Rendering/MeshVertexExtra.h
    Public/Rendering/SkinnedMeshTypes.h
    Public/Rendering/FurTypes.h
    Public/Rendering/FurMaterialAsset.h
    Public/Rendering/FurCoatDynamics.h
    Public/Rendering/CoatWetness.h
    Public/Rendering/CoatDroplets.h
    Public/Rendering/FurShellLod.h
    Public/Rendering/MaterialTypes.h
    Public/Rendering/ITextureHandleRegistrar.h
    Public/Rendering/ProceduralMeshGPUData.h
    Public/Rendering/SceneProxy.h
    Public/Rendering/SkyAtmosphere.h
    Public/Rendering/ViewClearance.h
    Public/Rendering/HeroSilhouettePass.h
    Public/Rendering/HighlightMaskPass.h
    Public/Rendering/HighlightOutlinePass.h
    Public/Rendering/HighlightTag.h
    Public/Rendering/SkySunLight.h
    Public/Rendering/VolumetricFog.h
    Public/Rendering/AccessibilityRenderSettings.h
    Public/Rendering/CloudShadow.h
    Public/Rendering/HeightFogGpuParams.h
    Public/Rendering/Wind.h
    Public/Rendering/RainModel.h
    Public/Rendering/EnvironmentParameters.h
    Public/Environment/EnvironmentDataLocation.h
    Public/Environment/EnvironmentState.h
    Public/Environment/EnvironmentSystem.h
    Public/Environment/RainSplashBudget.h
    Public/Environment/SunPath.h
    Public/Environment/WeatherSchedule.h
    Public/Rendering/EnvironmentGpuParams.h
    Public/Rendering/SkyOcclusion.h
    Public/Rendering/SkyOcclusionMapPass.h
    Public/Rendering/OverheadHeightMapPass.h
    Public/Rendering/VolumetricsPass.h
    Public/Rendering/RainCurtainPass.h
    Public/Rendering/FramePacket.h
    Public/Rendering/FrameCaptureTypes.h
    Public/Rendering/FrameCaptureHdrWriter.h
    Public/Rendering/AovExport.h
    Public/Rendering/CaptureSession.h
    Public/Rendering/FlashRiskAnalyzer.h
    Public/Rendering/FrameCaptureThumbnailEncoder.h
    Public/Rendering/RenderResourcesFwd.h
    Public/Rendering/RenderResourceContexts.h
    Public/Rendering/RenderResources.h
    Public/Rendering/ImpostorBake.h
    Public/Rendering/ImpostorMath.h
    Public/Rendering/LayerImpostorAsset.h
    Public/Rendering/RenderThread.h
    Public/Rendering/RenderWorld.h
    Public/Rendering/Screen.h
    Public/Rendering/View.h
    Public/Rendering/CanvasView.h
    Public/Rendering/IBoardProxySink.h
    Public/Rendering/Viewport.h
    Public/Rendering/CameraViewConstants.h
    Public/Rendering/DepthConvention.h
    Public/Rendering/CameraPicking.h
    Public/Rendering/ViewRenderPlan.h
    Public/Rendering/ViewportSnapshot.h
    Public/Rendering/SceneView.h
    Public/Rendering/RenderExtension/RenderExtension.h
    Public/Rendering/RenderExtension/RenderExtensionShadowCaster.h
    Public/Rendering/RenderExtension/RenderExtensionData.h
    Public/Rendering/RenderExtension/RenderExtensionHelpers.h
    Public/Rendering/InstanceBufferRing.h
    Public/Rendering/DynamicBufferRing.h
    Public/Rendering/DrawCommand.h
    Public/Rendering/DebugDrawQueue.h
    Public/Rendering/DebugDrawPass.h
    Public/Rendering/DebugOverlay.h
    Public/Rendering/FoliageMesh.h
    Public/Rendering/DecalPass.h
    Public/Rendering/DistortionPass.h
    Public/Rendering/FoliagePass.h
    Public/Rendering/ImpostorGBufferPass.h
    Public/Rendering/ImpostorBatch.h
    Public/Rendering/GrassPass.h
    Public/Rendering/WorldFieldPass.h
    Public/Rendering/WorldFieldTypes.h
    Public/Rendering/GrassGenerateReference.h
    Public/Rendering/GrassFieldGpuWindow.h
    Public/Rendering/GrassTileSelector.h
    Public/Rendering/FoliageTypes.h
    Public/Rendering/RibbonTrailTypes.h
    Public/Rendering/RibbonTrailRenderer.h
    Public/Rendering/DecalTypes.h
    Public/Rendering/DistortionTypes.h
    Public/Rendering/RenderingCoordinator.h
    Public/Rendering/RenderGraph/RenderGraphTypes.h
    Public/Rendering/RenderGraph/RenderGraphResourceNames.h
    Public/Rendering/RenderGraph/RenderGraphBuilder.h
    Public/Rendering/RenderGraph/RenderGraphDump.h
    Public/Rendering/RenderGraph/IRenderGraphPass.h
    Public/Rendering/RenderGraph/RenderGraphResources.h
    Public/Rendering/RenderGraph/RenderGraph.h
    Public/Rendering/RenderGraph/LegacyViewPassAdapter.h
    Public/Rendering/RenderFrameExecutor.h
    Public/Rendering/CompositePass.h
    Public/Rendering/ColorSpaceMath.h
    Public/Rendering/PresentationPass.h
    Public/Rendering/PresentationComposer.h
    Public/Rendering/PersistentResourceCache.h
    Public/Rendering/SceneRenderer.h
    Public/Rendering/ViewRenderContext.h
    Public/Rendering/IViewPass.h
    Public/Rendering/SharedResourceRegistry.h
    Public/Rendering/PostProcessStack.h
    Public/Rendering/GBufferPass.h
    Public/Rendering/WetSurface.h
    Public/Rendering/SkyAtmospherePass.h
    Public/Rendering/DDGIProbePass.h
    Public/Rendering/ShadowMapPass.h
    Public/Rendering/LightingPass.h
    Public/Rendering/RayTracingShadowPass.h
    Public/Rendering/ToneMappingPass.h
    Public/Rendering/AcesOutputLut.h
    Public/Rendering/VignettePass.h
    Public/Rendering/ScentTrailRenderData.h
    Public/Rendering/ScentTrailPass.h
    Public/Rendering/LetterboxPass.h
    Public/Rendering/BloomPass.h
    Public/Rendering/SSAOPass.h
    Public/Rendering/QualitySettings.h
    Public/Rendering/QualityManager.h
    Public/Rendering/DynamicResolutionController.h
    Public/Rendering/FXAAPass.h
    Public/Rendering/UpscalePass.h
    Public/Rendering/SSRPass.h
    Public/Rendering/ForwardPass.h
    Public/Rendering/ShaderManager.h
    Public/Rendering/NeuralMaterialResource.h
    Public/Rendering/NeuralMaterialDecoder.h
    Public/Rendering/NeuralMaterialDecodePass.h
    Public/Rendering/MegaGeometryPass.h
    Public/Rendering/HiZPyramidPass.h
    Public/Rendering/SkinningComputePass.h
    Public/Rendering/MaterialTileClassifyPass.h
    Public/Rendering/ShadowProbePass.h
    Public/Rendering/VirtualShadowMapPass.h
    Public/Rendering/VirtualShadowMapPages.h
    Public/Rendering/VirtualShadowMapRaster.h
    Public/Rendering/ShadowMethod.h
    Public/Rendering/VirtualShadowMapClipmap.h
    Public/Rendering/VirtualShadowMapPointLights.h
    Public/Rendering/VirtualShadowMapSample.h
    Public/Rendering/VisibilityRasterPass.h
    Public/Rendering/VisibilitySwRaster.h
    Public/Rendering/VisibilityResolvePass.h
    Public/Rendering/VisibilityMaterialTable.h
    Public/Rendering/VisibilityBufferMode.h
    # MegaGeometry types
    Public/Rendering/MegaGeometry/MegaGeometryTypes.h
    Public/Rendering/MegaGeometry/MeshClusterizer.h
    Public/Rendering/MegaGeometry/MeshSimplifier.h
    Public/Rendering/MegaGeometry/ClusterGroupBuilder.h
    Public/Rendering/MegaGeometry/LODHierarchyBuilder.h
    # 地形
    Public/Rendering/Terrain/TerrainHeightField.h
    Public/Rendering/Terrain/TerrainMaterialDesc.h
    Public/Rendering/Terrain/TerrainSystem.h
    Public/Rendering/Terrain/TerrainPlacementGround.h
    Public/Scatter/ScatterSystem.h
    # Object
    Public/Object/Invocation.h
    Public/Object/ObjectCast.h
    Public/Object/ObjectHandle.h
    Public/Object/ObjectHeap.h
    Public/Object/ObjectPropertyOps.h
    Public/Object/ObjectReference.h
    Public/Object/ObjectResolver.h
    Public/Object/PropertyBag.h
    Public/Object/ReferenceCollector.h
    Public/Object/EntityHandle.h
    Public/Object/EntityRefId.h
    Public/Object/PrefabAsset.h
    Public/Object/Resource.h
    Public/Object/ResourceRef.h
    Public/Object/RuntimeSchema.h
    Public/Object/SchemaProjection.h
    Public/Object/Entity.h
    Public/Object/ResourceRegistry.h
    Public/Object/World.h
    Public/Component/SpringArmComponent.h
    Public/Component/ViewClearanceComponent.h
    Public/Component/GhostPoseComponent.h
    Public/Component/SkyOccluderComponent.h
    Public/Component/HighlightComponent.h
    Public/Component/LocalFogVolumeComponent.h
    Public/Component/SpringArmTypes.h
    # Engine
    Public/Engine/NorvesEngine.h
    Public/Engine/SkeletalAssetSession.h
    Public/Scripting/ScriptBindingRegistry.h
    Public/Scripting/ScriptRuntime.h
    Public/Component/ScriptComponent.h
    Public/Engine/IEngine.h
    Public/Engine/AssetRegistry.h
    # Resource
    Public/Resource/MeshResource.h
    Public/Resource/MaterialResource.h
    Public/Resource/GLTFAnalyzer.h
    Public/Resource/SkeletalGltfData.h
    Public/Resource/SkeletalImportOptions.h
    Public/Resource/SkeletalLimits.h
    Public/Resource/SkeletalSubMesh.h
    Public/Resource/SkeletalMaterialBindings.h
    Public/Resource/SkinnedMeshResource.h
    Public/Resource/FontAtlas.h
    Public/Resource/InputGlyphSet.h
    Public/Resource/FontFaceCache.h
    # Component
    Public/Component/Component.h
    Public/Component/WorldFieldInteractorComponent.h
    Public/Component/TickGroup.h
    Public/Component/BoardComponent.h
    Public/Component/TextComponent.h
    Public/Component/InputPromptComponent.h
    Public/Component/BillboardComponent.h
    Public/Component/ImpostorComponent.h
    Public/Component/MeshComponent.h
    Public/Component/SkinnedMeshComponent.h
    Public/Component/MegaGeometryComponent.h
    Public/Component/GrassFieldComponent.h
    Public/Component/WitherSourceComponent.h
    Public/Component/ProtectionRegionComponent.h
    Public/Component/FootSplashComponent.h
    Public/Component/GroundContactComponent.h
    Public/Component/FurCoatComponent.h
    Public/Component/ParticleEmitterComponent.h
    Public/Component/MegaGeometryScatterComponent.h
    Public/Component/LightComponent.h
    Public/Component/DirectionalLightComponent.h
    Public/Component/PointLightComponent.h
    Public/Component/SpotLightComponent.h
    Public/Component/CameraComponent.h
    # Math
    Public/Math/HalfFloat.h
    Public/Math/MathForward.h
    Public/Math/MathTypes.h
    Public/Math/Matrix4x4.h
    Public/Math/MatrixUtils.h
    Public/Math/Quaternion.h
    Public/Math/QuaternionUtils.h
    Public/Math/Transform.h
    Public/Math/Vector2.h
    Public/Math/Vector3.h
    Public/Math/Vector4.h
    Public/Math/VectorUtils.h
    Public/Math/CriticalDamping.h
    Public/Camera/CameraCollisionSolver.h
    Public/Camera/LockOnTarget.h
    Public/Camera/SceneCameraProbe.h
    Public/Animation/GroundQuery.h
    Public/Locomotion/QuadrupedLocomotionModel.h
    Public/Locomotion/QuadrupedLocomotionParams.h
    Public/Locomotion/QuadrupedLocomotionJson.h
    Public/Math/GeometryTypes.h
    Public/Math/GeometryIntersection.h
    Public/Math/ConvexGeometry.h
    Public/Math/Curves.h
    Public/Math/PolylinePath.h
    # Thread
    Public/Thread/Atomic.h
    Public/Thread/ConditionVariable.h
    Public/Thread/Fiber.h
    Public/Thread/FrameAsyncQueue.h
    Public/Thread/JobSystem.h
    Public/Thread/Mutex.h
    Public/Thread/ReadWriteLock.h
    Public/Thread/RingBuffer.h
    Public/Thread/Task.h
    Public/Thread/Thread.h
    Public/Thread/ThreadLocalStorage.h
    Public/Thread/WorkStealingQueue.h
    # RHI
    Public/RHI/RHIDeviceDesc.h
    Public/RHI/DeviceSelectionPolicy.h
    Public/RHI/RHIDeviceFactory.h
    Public/RHI/RHITypes.h
    Public/RHI/FormatInfo.h
    Public/RHI/IBuffer.h
    Public/RHI/ITexture.h
    Public/RHI/ISampler.h
    Public/RHI/IShader.h
    Public/RHI/ICommandList.h
    Public/RHI/IndirectCommands.h
    Public/RHI/ISwapChain.h
    Public/RHI/PresentModeSelection.h
    Public/RHI/PresentationSurfaceSelection.h
    Public/RHI/IRenderPass.h
    Public/RHI/IFramebuffer.h
    Public/RHI/IPipeline.h
    Public/RHI/IDescriptorSet.h
    Public/RHI/IDevice.h
    Public/RHI/RHIErrors.h
    Public/RHI/DeviceCapabilities.h
    Public/RHI/IShaderCompiler.h
    Public/RHI/IGPUResourceAllocator.h
    Public/RHI/TransientResourcePool.h
    # Memory
    Public/Memory/FrameAllocator.h
    Public/Memory/GlobalAllocator.h
    Public/Memory/IAllocator.h
    Public/Memory/MemoryConfig.h
    Public/Memory/MemorySystem.h
    Public/Memory/PoolAllocator.h
    Public/Memory/SizeClassAllocator.h
    Public/Memory/StackAllocator.h
    Public/Memory/ThreadLocalCache.h
    # Random
    Public/Random/Random.h
    Public/Random/RandomDistributions.h
    Public/Random/RandomUtility.h
    Public/Random/RandomStream.h
    Public/Random/RandomStreamRegistry.h
    Public/Random/RandomHash.h
    # FileStream
    Public/FileStream/IFileStream.h
    Public/FileStream/FileStream.h
    Public/FileStream/AsyncFileStream.h
    Public/FileStream/FileStreamForward.h
    Public/FileStream/FileStreamModule.h
    Public/FileStream/Package.h
    # Input
    Public/Input/InputTypes.h
    Public/Input/InputAxisMath.h
    Public/Input/InputButtonState.h
    Public/Input/InputArmedState.h
    Public/Input/InputRebindCaptureState.h
    Public/Input/GamepadTypes.h
    Public/Input/ActiveDeviceKind.h
    Public/Input/InputBindingTypes.h
    Public/Input/InputActionSettings.h
    Public/Input/InputActionRuntime.h
    Public/Input/InputBindingSet.h
    Public/Input/InputBindingNames.h
    Public/Input/InputBindingJson.h
    Public/Input/IInputBindingStore.h
    Public/Input/InputBindingPersistence.h
    Public/Input/InputMapper.h
    Public/Input/InputGlyphResolver.h
    Public/Input/InputRebindCaptureManager.h
    Public/Input/InputDebugOverlayController.h
    Public/Input/InputDebugOverlayState.h
    Public/Input/InputState.h
    Public/Input/InputSystem.h
    Public/Input/IInputController.h
    Public/Input/InputRouter.h
    Public/Input/IInputDevice.h
    Public/Input/HapticsEnvelopeMath.h
    Public/Input/HapticsOutputState.h
    Public/Input/HapticsPlaybackTime.h
    Public/Input/HapticsService.h
    Public/Input/HapticsJson.h
    Public/Input/MayaCameraController.h
    Public/Input/FreeFlyCameraController.h
    Public/Input/CameraPath.h
    Public/Input/LightController.h
    Public/Rendering/PathTracingExrOutput.h
    Public/Rendering/ExrImageWriter.h
    Public/Rendering/PngWriter16.h
)

# TinyEXR v3.2.0 の C API を独立した静的ライブラリに閉じ込める。
file(GLOB TINYEXR_V3_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/src/*.c")
add_library(NorvesThirdParty_TinyEXR STATIC
    ${TINYEXR_V3_SOURCES}
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/deps/zstd/tinyexr_zstd.c)
target_include_directories(NorvesThirdParty_TinyEXR PRIVATE
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/include
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/src
    ${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/deps/zstd)
set_target_properties(NorvesThirdParty_TinyEXR PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON
    FOLDER "Library/ThirdParty")
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(NorvesThirdParty_TinyEXR PRIVATE /experimental:c11atomics)
endif()

add_subdirectory(${CMAKE_SOURCE_DIR}/Library/ThirdParty/zstd ${CMAKE_BINARY_DIR}/ThirdParty/zstd)

# ライブラリの作成
add_library(${MODULE_NAME} STATIC ${PRIVATE_SOURCES} ${PUBLIC_HEADERS})

# インクルードディレクトリの設定
target_include_directories(${MODULE_NAME}
    PUBLIC 
        ${CMAKE_SOURCE_DIR}/Library  # Core/Public/... のパスでアクセス可能にする
        ${CMAKE_SOURCE_DIR}/Library/Core/Public  # Container/String.h のような相対インクルード用
    PRIVATE 
        Private
        ${CMAKE_SOURCE_DIR}/Library/ThirdParty/stb  # stb_image.h
        ${CMAKE_SOURCE_DIR}/Library/ThirdParty/tinyexr/include
)

# NorvesLib の全ターゲット(Core・Modules・Game・Tools)の /utf-8 はここ 1 か所で付け、Core をリンクする側へ PUBLIC で届ける。
# ThirdParty は Core をリンクしないので付かない。ソースと実行時の文字コードを UTF-8 にそろえ、日本語のログは UTF-8 のまま出す。
if(MSVC)
    target_compile_options(${MODULE_NAME} PUBLIC $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()

target_compile_definitions(${MODULE_NAME}
    PUBLIC
        NORVES_BUILD_DEBUG=$<IF:$<CONFIG:Debug>,1,0>
        NORVES_BUILD_DEVELOPMENT=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_BUILD_RELEASE=$<IF:$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>,1,0>
        NORVES_ENABLE_LOGGING=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_ENABLE_DEBUG_OUTPUT=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_ENABLE_STATS=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_ENABLE_RENDERGRAPH_DUMP=$<IF:$<CONFIG:Debug>,1,0>
        NORVES_ENABLE_PROFILING=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_ENABLE_STARTUP_PROFILE=$<IF:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,1,0>
        NORVES_ENABLE_CORE_TEXT=$<BOOL:${NORVES_ENABLE_CORE_TEXT}>
)

# ビルド ID(版 + git の短いハッシュ + dirty)を毎ビルドで生成して Core に入れる(Diagnostics/BuildInfo.h)。
# 中身が変わったときだけ BuildInfo.cpp を書き換えるので、変わらなければ再コンパイル・再リンクは起きない。
# 構成名は .cpp に書かず、生成した .cpp だけにソース単位の定義で渡す(構成を切り替えても書き換えない)。
find_package(Git QUIET)
set(NORVES_BUILD_INFO_DIR "${CMAKE_BINARY_DIR}/generated/Diagnostics")
set(NORVES_BUILD_INFO_SOURCE "${NORVES_BUILD_INFO_DIR}/BuildInfo.cpp")
set(NORVES_BUILD_INFO_SCRIPT "${CMAKE_SOURCE_DIR}/cmake/GenerateBuildInfo.cmake")
set(NORVES_BUILD_INFO_ARGS
    "-DNORVES_SOURCE_DIR=${CMAKE_SOURCE_DIR}"
    "-DNORVES_GIT_EXECUTABLE=${GIT_EXECUTABLE}"
    "-DNORVES_VERSION=${CMAKE_PROJECT_VERSION}"
    "-DNORVES_OUTPUT_DIR=${NORVES_BUILD_INFO_DIR}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" ${NORVES_BUILD_INFO_ARGS} "-DNORVES_BUILD_CONFIG=" -P "${NORVES_BUILD_INFO_SCRIPT}"
    RESULT_VARIABLE NORVES_BUILD_INFO_RESULT)
if(NOT NORVES_BUILD_INFO_RESULT EQUAL 0)
    message(FATAL_ERROR "ビルド ID の生成に失敗した(cmake/GenerateBuildInfo.cmake)")
endif()
add_custom_target(NorvesBuildInfo ALL
    COMMAND "${CMAKE_COMMAND}" ${NORVES_BUILD_INFO_ARGS} "-DNORVES_BUILD_CONFIG=$<CONFIG>" -P "${NORVES_BUILD_INFO_SCRIPT}"
    BYPRODUCTS "${NORVES_BUILD_INFO_SOURCE}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    VERBATIM)
set_target_properties(NorvesBuildInfo PROPERTIES FOLDER "Library")
add_dependencies(${MODULE_NAME} NorvesBuildInfo)
target_sources(${MODULE_NAME} PRIVATE "${NORVES_BUILD_INFO_SOURCE}")
set_source_files_properties("${NORVES_BUILD_INFO_SOURCE}" PROPERTIES
    COMPILE_DEFINITIONS "NORVES_BUILD_CONFIG_NAME=\"$<CONFIG>\"")
# Release には BuildInfo.cpp を参照するコードが無く、静的ライブラリから exe に入らない。
# 保管の台本が exe からビルド ID を読めるよう、Core を使うリンクに印の記号(x64 の C の名前)を入れる。
if(MSVC)
    target_link_options(${MODULE_NAME} INTERFACE "/INCLUDE:NorvesBuildIdMarker")
endif()

# shaderc（Vulkan SDK同梱のランタイムシェーダーコンパイラ）
find_library(SHADERC_LIB_RELEASE shaderc_combined PATHS $ENV{VULKAN_SDK}/Lib)
find_library(SHADERC_LIB_DEBUG shaderc_combinedd PATHS $ENV{VULKAN_SDK}/Lib)
if(NOT SHADERC_LIB_RELEASE OR NOT SHADERC_LIB_DEBUG)
    message(FATAL_ERROR "shaderc libraries not found in Vulkan SDK")
endif()

# Slang SDK（オプション - Neural Shaders用）
set(SLANG_SDK_DIR "" CACHE PATH "Path to Slang SDK root directory")
if(SLANG_SDK_DIR AND EXISTS "${SLANG_SDK_DIR}/include/slang.h")
    set(NORVES_HAS_SLANG TRUE)
    find_library(SLANG_LIB slang PATHS "${SLANG_SDK_DIR}/lib" "${SLANG_SDK_DIR}/bin")
    message(STATUS "Slang SDK found: ${SLANG_SDK_DIR}")
else()
    set(NORVES_HAS_SLANG FALSE)
    message(STATUS "Slang SDK not found (SLANG_SDK_DIR not set or invalid). Neural shader compilation disabled.")
endif()

# 依存関係の設定
target_link_libraries(${MODULE_NAME}
    PUBLIC
        Vulkan::Vulkan
        NorvesThirdParty_AngelScript
    PRIVATE
        NorvesThirdParty_TinyEXR
        NorvesThirdParty_Zstd
        $<$<CONFIG:Debug>:${SHADERC_LIB_DEBUG}>
        $<$<NOT:$<CONFIG:Debug>>:${SHADERC_LIB_RELEASE}>
)

if(NORVES_ENABLE_CORE_TEXT)
    target_link_libraries(${MODULE_NAME} PRIVATE freetype)
endif()

# Slang SDKリンク（オプション）
if(NORVES_HAS_SLANG)
    target_include_directories(${MODULE_NAME} PRIVATE "${SLANG_SDK_DIR}/include")
    target_link_libraries(${MODULE_NAME} PRIVATE ${SLANG_LIB})
    target_compile_definitions(${MODULE_NAME} PRIVATE NORVES_HAS_SLANG)
endif()

# Vulkan設定
target_compile_definitions(${MODULE_NAME} PRIVATE VULKAN_HPP_NO_EXCEPTIONS)

# 配布の構成はソースツリーの絶対パスを焼かない（資産・シェーダー・cook の出力は実行ファイルの隣か起動引数から決める）。
# 開発の構成だけ、ソースツリーと build のパスを実行時の場所の既定として定義する。読むのは RuntimePaths.cpp だけ。
option(NORVES_DISTRIBUTION_BUILD "ソースツリーのパスを焼かない配布の構成" OFF)
if(NOT NORVES_DISTRIBUTION_BUILD)
    # シェーダーアセットディレクトリ（ソースからランタイムコンパイル用）
    set(NORVES_SHADER_DIR "${CMAKE_SOURCE_DIR}/Assets/Shaders")
    string(REPLACE "\\" "/" NORVES_SHADER_DIR "${NORVES_SHADER_DIR}")

    # アセットルートディレクトリ（テクスチャ、モデル等のリソース用）
    set(NORVES_ASSET_DIR "${CMAKE_SOURCE_DIR}/Assets")
    string(REPLACE "\\" "/" NORVES_ASSET_DIR "${NORVES_ASSET_DIR}")

    target_compile_definitions(${MODULE_NAME}
        PRIVATE
            NORVES_SHADER_DIR="${NORVES_SHADER_DIR}"
            NORVES_ASSET_DIR="${NORVES_ASSET_DIR}"
    )

    # cook の出力のディレクトリ（そのファイルにだけ定義する）
    string(REPLACE "\\" "/" NORVES_COOKED_ASSET_DIR "${CMAKE_BINARY_DIR}/CookedAssets")
    set_source_files_properties(Private/Platform/RuntimePaths.cpp
        PROPERTIES COMPILE_DEFINITIONS "NORVES_COOKED_ASSET_DIR=\"${NORVES_COOKED_ASSET_DIR}\""
    )
else()
    # 配布の構成の印。Core を使う側(Game など)にも見せる
    target_compile_definitions(${MODULE_NAME} PUBLIC NORVES_BUILD_DISTRIBUTION=1)
endif()

# C++23の設定
target_compile_features(${MODULE_NAME} PUBLIC cxx_std_23)

# Windows固有の設定
if(WIN32)
    target_link_libraries(${MODULE_NAME} PRIVATE Xinput shell32 ole32 shcore dxgi)
    target_compile_definitions(${MODULE_NAME} PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

# オーバーレイ UI 等のモジュールは、その描画を抽象 RHI::I* だけで自前に行う。
# よって Core は特定 UI 実装やそのサードパーティ依存を一切リンク/参照しない
# (Core は RHI 抽象のみを公開し、各モジュールがそれだけで描画する)。

# IDEでのファイル整理（Visual Studio等）
source_group("Public Headers" FILES ${PUBLIC_HEADERS})
source_group("Private Sources" FILES ${PRIVATE_SOURCES})
source_group("RHI/Private" FILES 
    Private/RHI/Vulkan/VulkanBuffer.cpp
    Private/RHI/Vulkan/VulkanCommandList.cpp
    Private/RHI/Vulkan/VulkanDescriptorSet.cpp
    Private/RHI/Vulkan/VulkanDevice.cpp
    Private/RHI/Vulkan/VulkanDeviceDiagnostics.cpp
    Private/RHI/Vulkan/VulkanFramebuffer.cpp
    Private/RHI/Vulkan/VulkanGPUResourceAllocator.cpp
    Private/RHI/Vulkan/VulkanPipeline.cpp
    Private/RHI/Vulkan/VulkanRenderPass.cpp
    Private/RHI/Vulkan/VulkanSampler.cpp
    Private/RHI/Vulkan/VulkanShader.cpp
    Private/RHI/Vulkan/VulkanShaderCompiler.cpp
    Private/RHI/Vulkan/VulkanSlangCompiler.cpp
    Private/RHI/Vulkan/VulkanSwapChain.cpp
    Private/RHI/Vulkan/VulkanTexture.cpp
)
