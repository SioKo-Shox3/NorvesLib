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

# 別のディレクトリから後で追加された依存も、構成の最後にまとめて検査する。
function(norves_store_check_domain_dependencies)
    get_target_property(source_dir NorvesStoreDomain SOURCE_DIR)
    set(violations "")

    foreach(prefix IN ITEMS "" "INTERFACE_")
        # リンク先は Core だけを許し、オプションや検索先を使った追加も止める。
        get_property(links TARGET NorvesStoreDomain PROPERTY ${prefix}LINK_LIBRARIES)
        foreach(link IN LISTS links)
            if(NOT link STREQUAL "Core")
                string(APPEND violations "\n  ${prefix}LINK_LIBRARIES=${link}")
            endif()
        endforeach()

        foreach(property IN ITEMS ${prefix}LINK_OPTIONS ${prefix}LINK_DIRECTORIES)
            get_property(values TARGET NorvesStoreDomain PROPERTY ${property})
            foreach(value IN LISTS values)
                string(APPEND violations "\n  ${property}=${value}")
            endforeach()
        endforeach()

        # SDK のヘッダーを取り込まないよう、検索先を Public と Private に限る。
        get_property(includes TARGET NorvesStoreDomain PROPERTY ${prefix}INCLUDE_DIRECTORIES)
        foreach(dir IN LISTS includes)
            if(NOT dir STREQUAL "${source_dir}/Public" AND NOT dir STREQUAL "${source_dir}/Private")
                string(APPEND violations "\n  ${prefix}INCLUDE_DIRECTORIES=${dir}")
            endif()
        endforeach()
    endforeach()

    # BOM 直後の先頭行も含め、SDK の include とソースからの直接リンクを検出する。
    get_target_property(sources NorvesStoreDomain SOURCES)
    string(ASCII 239 187 191 store_utf8_bom)
    foreach(source IN LISTS sources)
        if(NOT IS_ABSOLUTE "${source}")
            set(source "${source_dir}/${source}")
        endif()
        file(READ "${source}" store_source_text)
        string(TOLOWER "${store_source_text}" store_source_lower)
        if(store_source_lower MATCHES "(^|^${store_utf8_bom}|\n)[ \t]*#[ \t]*include[ \t]*[<\"](steam/|steam_api|isteam|eos_|galaxy/)")
            string(APPEND violations "\n  SOURCES=${source} (ストア SDK の include)")
        endif()
        if(store_source_lower MATCHES "#[ \t]*pragma[ \t]+comment[ \t]*[(][ \t]*lib")
            string(APPEND violations "\n  SOURCES=${source} (#pragma comment(lib))")
        endif()
    endforeach()

    if(NOT violations STREQUAL "")
        message(FATAL_ERROR
            "NorvesStoreDomain のリンク先は Core に限ります。"
            "リンクオプション、リンクディレクトリ、ストア SDK のヘッダーは使用できません。\n"
            "ヘッダーの検索先は Store の Public と Private に限ります。${violations}")
    endif()
endfunction()

cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL norves_store_check_domain_dependencies)
