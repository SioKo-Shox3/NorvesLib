file(GLOB_RECURSE VIDEO_PUBLIC_HEADERS CONFIGURE_DEPENDS Public/Video/*.h)
file(GLOB_RECURSE VIDEO_DOMAIN_SOURCES CONFIGURE_DEPENDS
    Private/Video/*.cpp
    Private/Video/*.h
)
list(FILTER VIDEO_DOMAIN_SOURCES EXCLUDE REGEX "/VideoModule[.]cpp$")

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

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES
    ${VIDEO_PUBLIC_HEADERS}
    ${VIDEO_DOMAIN_SOURCES}
)
