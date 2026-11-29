# 演出機能のファイルを後から追加するときも CMakeLists.txt を書き換えずに済むよう、GLOB で集める。
file(GLOB_RECURSE CINEMATIC_PUBLIC_HEADERS CONFIGURE_DEPENDS Public/Cinematic/*.h)
file(GLOB_RECURSE CINEMATIC_DOMAIN_SOURCES CONFIGURE_DEPENDS
    Private/Cinematic/*.cpp
    Private/Cinematic/*.h
)
list(FILTER CINEMATIC_DOMAIN_SOURCES EXCLUDE REGEX "/CinematicModule[.]cpp$")

add_library(NorvesCinematicDomain STATIC
    ${CINEMATIC_PUBLIC_HEADERS}
    ${CINEMATIC_DOMAIN_SOURCES}
)
target_link_libraries(NorvesCinematicDomain PUBLIC Core)
target_include_directories(NorvesCinematicDomain
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesCinematicDomain PRIVATE cxx_std_23)

add_library(NorvesModule_Cinematic STATIC
    Private/Cinematic/CinematicModule.cpp
    ${CINEMATIC_PUBLIC_HEADERS}
)
target_link_libraries(NorvesModule_Cinematic PUBLIC NorvesCinematicDomain)
target_include_directories(NorvesModule_Cinematic
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesModule_Cinematic PRIVATE cxx_std_23)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES
    ${CINEMATIC_PUBLIC_HEADERS}
    ${CINEMATIC_DOMAIN_SOURCES}
    Private/Cinematic/CinematicModule.cpp
)
