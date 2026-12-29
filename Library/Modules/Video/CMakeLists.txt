file(GLOB_RECURSE VIDEO_PUBLIC_HEADERS CONFIGURE_DEPENDS Public/Video/*.h)
file(GLOB_RECURSE VIDEO_DOMAIN_SOURCES CONFIGURE_DEPENDS
    Private/Video/*.cpp
    Private/Video/*.h
)
set(VIDEO_MODULE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/Private/Video/VideoModule.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Private/Video/VideoOverlayPass.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Private/Video/VideoOverlayPass.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Private/Video/VideoStagingPool.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Private/Video/VideoStagingPool.h
)
list(REMOVE_ITEM VIDEO_DOMAIN_SOURCES ${VIDEO_MODULE_SOURCES})
list(FILTER VIDEO_DOMAIN_SOURCES EXCLUDE REGEX "/Private/Video/Dav1d/")

add_library(NorvesVideoDomain STATIC
    ${VIDEO_PUBLIC_HEADERS}
    ${VIDEO_DOMAIN_SOURCES}
)
target_link_libraries(NorvesVideoDomain PUBLIC Core NorvesAudioDomain)
target_include_directories(NorvesVideoDomain
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesVideoDomain PRIVATE cxx_std_23)

add_library(NorvesVideoDecoder_Dav1d STATIC
    Private/Video/Dav1d/Dav1dVideoDecoder.cpp
    Public/Video/Dav1dVideoDecoder.h
)
target_link_libraries(NorvesVideoDecoder_Dav1d
    PUBLIC NorvesVideoDomain
    PRIVATE NorvesThirdParty_Dav1d
)
target_compile_features(NorvesVideoDecoder_Dav1d PRIVATE cxx_std_23)

add_library(NorvesModule_Video STATIC
    ${VIDEO_MODULE_SOURCES}
    ${VIDEO_PUBLIC_HEADERS}
)
target_link_libraries(NorvesModule_Video
    PUBLIC NorvesVideoDomain
    PRIVATE NorvesVideoDecoder_Dav1d
)
target_include_directories(NorvesModule_Video
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesModule_Video PRIVATE cxx_std_23)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES
    ${VIDEO_MODULE_SOURCES}
    Private/Video/Dav1d/Dav1dVideoDecoder.cpp
    ${VIDEO_PUBLIC_HEADERS}
    ${VIDEO_DOMAIN_SOURCES}
)
