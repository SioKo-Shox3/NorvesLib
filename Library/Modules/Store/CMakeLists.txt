# ストアの共通処理を Core のみに依存する静的ライブラリとして構築する。
set(STORE_PUBLIC_HEADERS
    Public/Store/StoreTypes.h
    Public/Store/IStoreService.h
    Public/Store/StoreAchievementTable.h
    Public/Store/StorePreflight.h
)

add_library(NorvesStoreDomain STATIC
    ${STORE_PUBLIC_HEADERS}
    Private/Store/StoreAchievementTable.cpp
    Private/Store/StorePreflight.cpp
    Private/Store/StoreBackend.h
    Private/Store/NullStoreBackend.h
    Private/Store/NullStoreBackend.cpp
    Private/Store/StoreDomain.h
    Private/Store/StoreDomain.cpp
)
target_link_libraries(NorvesStoreDomain PUBLIC Core)
target_include_directories(NorvesStoreDomain
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesStoreDomain PRIVATE cxx_std_23)

get_target_property(store_domain_sources NorvesStoreDomain SOURCES)
source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${store_domain_sources})

# ストアサービスをエンジンのモジュールとして登録する。
add_library(NorvesModule_Store STATIC
    Public/Store/IStoreModule.h
    Private/Store/StoreModule.cpp
    Private/Store/StoreOverlayPauseLink.h
    Private/Store/StoreOverlayPauseLink.cpp
)
target_link_libraries(NorvesModule_Store PUBLIC NorvesStoreDomain)
target_include_directories(NorvesModule_Store
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private
)
target_compile_features(NorvesModule_Store PRIVATE cxx_std_23)

get_target_property(store_module_sources NorvesModule_Store SOURCES)
source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${store_module_sources})

# 共通処理からストアの SDK や個別の実装への依存を検出する。
get_target_property(store_domain_links NorvesStoreDomain LINK_LIBRARIES)
string(JOIN ";" store_domain_link_text ${store_domain_links})
string(TOLOWER "${store_domain_link_text}" store_domain_link_lower)
if(store_domain_link_lower MATCHES "steam_api|steam|eos_sdk|galaxy|norvesstorebackend_|norvesmodule_store")
    message(FATAL_ERROR "NorvesStoreDomain はストアの SDK にリンクしてはいけません: ${store_domain_link_text}")
endif()

# BOM の直後にある先頭行の include も検査する。
string(ASCII 239 187 191 store_utf8_bom)
foreach(store_source IN LISTS store_domain_sources)
    file(READ "${store_source}" store_source_text)
    string(TOLOWER "${store_source_text}" store_source_lower)
    if(store_source_lower MATCHES "(^|^${store_utf8_bom}|\n)[ \t]*#[ \t]*include[ \t]*[<\"](steam/|steam_api|isteam|eos_|galaxy/)")
        message(FATAL_ERROR "ストアの SDK の include が NorvesStoreDomain に入っています: ${store_source}")
    endif()
endforeach()
