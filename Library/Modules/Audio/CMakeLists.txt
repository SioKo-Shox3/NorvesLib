# stb_vorbis の独立した静的ターゲットを登録する。
if(NOT TARGET NorvesThirdParty_StbVorbis)
    add_subdirectory(${CMAKE_SOURCE_DIR}/Library/ThirdParty/stb_vorbis
        ${CMAKE_BINARY_DIR}/ThirdParty/stb_vorbis)
endif()

set(AUDIO_PUBLIC_HEADERS
    Public/Audio/AmbienceMixer.h
    Public/Audio/AudioClipResource.h
    Public/Audio/AudioStreamResource.h
    Public/Audio/AudioComponent.h
    Public/Audio/AudioEventBinding.h
    Public/Audio/AudioGameModeOwner.h
    Public/Audio/AudioListener.h
    Public/Audio/AudioListenerComponent.h
    Public/Audio/AudioMixer.h
    Public/Audio/AudioNoiseEvents.h
    Public/Audio/AudioReverb.h
    Public/Audio/AudioSpatial.h
    Public/Audio/AudioTypes.h
    Public/Audio/AudioZoneComponent.h
    Public/Audio/FootstepSystem.h
    Public/Audio/IAudioModule.h
    Public/Audio/IAudioOcclusion.h
    Public/Audio/IAudioService.h
    Public/Audio/ImpactSoundMap.h
    Public/Audio/ISoundSystem.h
    Public/Audio/SoundBankTypes.h
    Public/Audio/SoundClip.h
)

# Core と stb_vorbis にだけリンクし、cook とランタイムが XAudio2 に依存せずに復号を共有する。
add_library(NorvesAudioDecode STATIC
    Public/Audio/AudioDecoder.h
    Private/Audio/Decode/VorbisDecoder.cpp
)
target_link_libraries(NorvesAudioDecode PUBLIC Core PRIVATE NorvesThirdParty_StbVorbis)
target_include_directories(NorvesAudioDecode
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesAudioDecode PRIVATE cxx_std_23)

add_library(NorvesAudioDomain STATIC
    ${AUDIO_PUBLIC_HEADERS}
    Private/Audio/AmbienceDefinition.h
    Private/Audio/AmbienceDefinition.cpp
    Private/Audio/AmbienceMixerImpl.h
    Private/Audio/AmbienceMixerImpl.cpp
    Private/Audio/AudioBackend.h
    Private/Audio/NullAudioBackend.h
    Private/Audio/NullAudioBackend.cpp
    Private/Audio/AudioClipResource.cpp
    Private/Audio/AudioStreamResource.cpp
    Private/Audio/AudioStreamFeeder.h
    Private/Audio/AudioStreamFeeder.cpp
    Private/Audio/AudioComponent.cpp
    Private/Audio/AudioGameModeOwner.cpp
    Private/Audio/AudioDomain.cpp
    Private/Audio/AudioDomain.h
    Private/Audio/AudioEventDefinition.h
    Private/Audio/AudioEventDefinition.cpp
    Private/Audio/AudioEventBindingImpl.h
    Private/Audio/AudioEventBindingImpl.cpp
    Private/Audio/AudioMixerConfig.cpp
    Private/Audio/AudioMixerConfig.h
    Private/Audio/AudioMixerDomain.cpp
    Private/Audio/AudioMixerDomain.h
    Private/Audio/AudioNoiseQueue.cpp
    Private/Audio/AudioReverb.cpp
    Private/Audio/AudioScriptBindings.h
    Private/Audio/AudioScriptBindings.cpp
    Private/Audio/AudioServiceModule.cpp
    Private/Audio/AudioListenerComponent.cpp
    Private/Audio/AudioListenerResolver.cpp
    Private/Audio/AudioListenerResolver.h
    Private/Audio/AudioOcclusionUpdater.h
    Private/Audio/AudioOcclusionUpdater.cpp
    Private/Audio/AudioSpatialHost.h
    Private/Audio/AudioSpatial.cpp
    Private/Audio/AudioZoneComponent.cpp
    Private/Audio/AudioZoneResolver.h
    Private/Audio/AudioZoneResolver.cpp
    Private/Audio/FootfallPhaseAccumulator.cpp
    Private/Audio/FootstepDefinition.h
    Private/Audio/FootstepDefinition.cpp
    Private/Audio/FootstepSystemImpl.h
    Private/Audio/FootstepSystemImpl.cpp
    Private/Audio/ImpactSoundMap.cpp
    Private/Audio/SoundBank.h
    Private/Audio/SoundBank.cpp
    Private/Audio/SoundClip.cpp
    Private/Audio/AudioClipLoader.h
    Private/Audio/AudioClipLoader.cpp
    Private/Audio/SoundSystem.h
    Private/Audio/SoundSystem.cpp
)
target_link_libraries(NorvesAudioDomain PUBLIC Core NorvesAudioDecode)
target_include_directories(NorvesAudioDomain
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesAudioDomain PRIVATE cxx_std_23)

add_library(NorvesAudioBackend_XAudio2 STATIC
    Private/Audio/AudioBackendFactory.h
    Private/Audio/XAudio2Backend.cpp
    Private/Audio/XAudio2BackendFactory.h
)
target_link_libraries(NorvesAudioBackend_XAudio2 PRIVATE Core NorvesAudioDomain xaudio2_8 ole32)
target_include_directories(NorvesAudioBackend_XAudio2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private)
target_compile_features(NorvesAudioBackend_XAudio2 PRIVATE cxx_std_23)

add_library(NorvesModule_Audio STATIC
    Private/Audio/AudioModule.cpp
    ${AUDIO_PUBLIC_HEADERS}
)
target_link_libraries(NorvesModule_Audio
    PUBLIC NorvesAudioDomain
    PRIVATE NorvesAudioBackend_XAudio2
)
target_include_directories(NorvesModule_Audio
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesModule_Audio PRIVATE cxx_std_23)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES
    Public/Audio/AudioDecoder.h
    Private/Audio/Decode/VorbisDecoder.cpp
    ${AUDIO_PUBLIC_HEADERS}
    Private/Audio/AmbienceDefinition.h
    Private/Audio/AmbienceDefinition.cpp
    Private/Audio/AmbienceMixerImpl.h
    Private/Audio/AmbienceMixerImpl.cpp
    Private/Audio/AudioBackend.h
    Private/Audio/NullAudioBackend.h
    Private/Audio/NullAudioBackend.cpp
    Private/Audio/AudioBackendFactory.h
    Private/Audio/AudioClipResource.cpp
    Private/Audio/AudioStreamResource.cpp
    Private/Audio/AudioStreamFeeder.h
    Private/Audio/AudioStreamFeeder.cpp
    Private/Audio/AudioComponent.cpp
    Private/Audio/AudioGameModeOwner.cpp
    Private/Audio/AudioDomain.cpp
    Private/Audio/AudioDomain.h
    Private/Audio/AudioEventDefinition.h
    Private/Audio/AudioEventDefinition.cpp
    Private/Audio/AudioEventBindingImpl.h
    Private/Audio/AudioEventBindingImpl.cpp
    Private/Audio/AudioMixerConfig.cpp
    Private/Audio/AudioMixerConfig.h
    Private/Audio/AudioMixerDomain.cpp
    Private/Audio/AudioMixerDomain.h
    Private/Audio/AudioNoiseQueue.cpp
    Private/Audio/AudioReverb.cpp
    Private/Audio/AudioModule.cpp
    Private/Audio/AudioScriptBindings.h
    Private/Audio/AudioScriptBindings.cpp
    Private/Audio/AudioServiceModule.cpp
    Private/Audio/AudioListenerComponent.cpp
    Private/Audio/AudioListenerResolver.cpp
    Private/Audio/AudioListenerResolver.h
    Private/Audio/AudioOcclusionUpdater.h
    Private/Audio/AudioOcclusionUpdater.cpp
    Private/Audio/AudioSpatialHost.h
    Private/Audio/AudioSpatial.cpp
    Private/Audio/AudioZoneComponent.cpp
    Private/Audio/AudioZoneResolver.h
    Private/Audio/AudioZoneResolver.cpp
    Private/Audio/FootfallPhaseAccumulator.cpp
    Private/Audio/FootstepDefinition.h
    Private/Audio/FootstepDefinition.cpp
    Private/Audio/FootstepSystemImpl.h
    Private/Audio/FootstepSystemImpl.cpp
    Private/Audio/ImpactSoundMap.cpp
    Private/Audio/SoundBank.h
    Private/Audio/SoundBank.cpp
    Private/Audio/SoundClip.cpp
    Private/Audio/AudioClipLoader.h
    Private/Audio/AudioClipLoader.cpp
    Private/Audio/SoundSystem.h
    Private/Audio/SoundSystem.cpp
    Private/Audio/XAudio2Backend.cpp
    Private/Audio/XAudio2BackendFactory.h
)
