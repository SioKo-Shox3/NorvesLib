# dav1d の AV1 復号処理を独立した静的ライブラリにまとめる。
# 取り込んだファイルと出所は UPSTREAM.json に記録している。
set(DAV1D_UPSTREAM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/upstream")
set(DAV1D_SRC "${DAV1D_UPSTREAM_DIR}/src")
set(DAV1D_INCLUDE "${DAV1D_UPSTREAM_DIR}/include")

option(NORVES_DAV1D_ENABLE_ASM "dav1d の x86-64 アセンブリを使う" OFF)
set(DAV1D_HAVE_ASM 0)
if(NORVES_DAV1D_ENABLE_ASM)
    find_program(NORVES_DAV1D_NASM_EXECUTABLE NAMES nasm)
    if(NORVES_DAV1D_NASM_EXECUTABLE)
        execute_process(
            COMMAND "${NORVES_DAV1D_NASM_EXECUTABLE}" -v
            RESULT_VARIABLE nasm_result
            OUTPUT_VARIABLE nasm_output
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(nasm_result STREQUAL "0" AND nasm_output MATCHES "NASM version ([0-9]+[.][0-9.]+)")
            set(nasm_version "${CMAKE_MATCH_1}")
            if(nasm_version VERSION_LESS 2.14)
                message(WARNING "NASM ${nasm_version} は 2.14 未満のため、dav1d を C だけでビルドします。")
            else()
                set(DAV1D_HAVE_ASM 1)
                message(STATUS "dav1d の x86-64 アセンブリに NASM ${nasm_version} を使います。")
            endif()
        else()
            message(WARNING "NASM のバージョンを確認できないため、dav1d を C だけでビルドします。")
        endif()
    else()
        message(WARNING "NASM が見つからないため、dav1d を C だけでビルドします。")
    endif()
endif()

set(VCS_TAG "1.5.5")
configure_file(config.h.in config.h @ONLY)
configure_file("${DAV1D_INCLUDE}/vcs_version.h.in" vcs_version.h @ONLY)

# 画素の格納幅に応じて同じソースを 2 回コンパイルする。
set(DAV1D_BITDEPTH_SOURCES
    ${DAV1D_SRC}/cdef_apply_tmpl.c
    ${DAV1D_SRC}/cdef_tmpl.c
    ${DAV1D_SRC}/fg_apply_tmpl.c
    ${DAV1D_SRC}/filmgrain_tmpl.c
    ${DAV1D_SRC}/ipred_prepare_tmpl.c
    ${DAV1D_SRC}/ipred_tmpl.c
    ${DAV1D_SRC}/itx_tmpl.c
    ${DAV1D_SRC}/lf_apply_tmpl.c
    ${DAV1D_SRC}/loopfilter_tmpl.c
    ${DAV1D_SRC}/looprestoration_tmpl.c
    ${DAV1D_SRC}/lr_apply_tmpl.c
    ${DAV1D_SRC}/mc_tmpl.c
    ${DAV1D_SRC}/recon_tmpl.c
)
foreach(depth IN ITEMS 8 16)
    add_library(NorvesThirdParty_Dav1d${depth} OBJECT ${DAV1D_BITDEPTH_SOURCES})
    target_compile_definitions(NorvesThirdParty_Dav1d${depth} PRIVATE BITDEPTH=${depth})
endforeach()

add_library(NorvesThirdParty_Dav1d STATIC
    ${DAV1D_SRC}/cdf.c
    ${DAV1D_SRC}/cpu.c
    ${DAV1D_SRC}/ctx.c
    ${DAV1D_SRC}/data.c
    ${DAV1D_SRC}/decode.c
    ${DAV1D_SRC}/dequant_tables.c
    ${DAV1D_SRC}/getbits.c
    ${DAV1D_SRC}/intra_edge.c
    ${DAV1D_SRC}/itx_1d.c
    ${DAV1D_SRC}/lf_mask.c
    ${DAV1D_SRC}/lib.c
    ${DAV1D_SRC}/log.c
    ${DAV1D_SRC}/mem.c
    ${DAV1D_SRC}/msac.c
    ${DAV1D_SRC}/obu.c
    ${DAV1D_SRC}/pal.c
    ${DAV1D_SRC}/picture.c
    ${DAV1D_SRC}/qm.c
    ${DAV1D_SRC}/ref.c
    ${DAV1D_SRC}/refmvs.c
    ${DAV1D_SRC}/scan.c
    ${DAV1D_SRC}/tables.c
    ${DAV1D_SRC}/thread_task.c
    ${DAV1D_SRC}/warpmv.c
    ${DAV1D_SRC}/wedge.c
    ${DAV1D_SRC}/win32/thread.c
    $<TARGET_OBJECTS:NorvesThirdParty_Dav1d8>
    $<TARGET_OBJECTS:NorvesThirdParty_Dav1d16>
)
target_include_directories(NorvesThirdParty_Dav1d INTERFACE "${DAV1D_INCLUDE}")

foreach(target IN ITEMS NorvesThirdParty_Dav1d NorvesThirdParty_Dav1d8 NorvesThirdParty_Dav1d16)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${DAV1D_UPSTREAM_DIR}"
        "${DAV1D_INCLUDE}"
        "${DAV1D_INCLUDE}/dav1d"
    )
    # clang-cl は Clang の stdatomic.h を使う。
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        target_include_directories(${target} BEFORE PRIVATE "${DAV1D_INCLUDE}/compat/msvc")
    endif()
    set_target_properties(${target} PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON
        FOLDER "Library/ThirdParty"
    )
    if(MSVC)
        target_compile_options(${target} PRIVATE /w)
    endif()
endforeach()

if(DAV1D_HAVE_ASM)
    # NASM 2.15 は BOM を命令として読むため、行ごとに読み込んで BOM なしで出力する。
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config.asm.in)
    file(STRINGS config.asm.in asm_lines ENCODING UTF-8)
    list(JOIN asm_lines "\n" asm_config)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/config.asm" CONTENT "${asm_config}\n")
    target_sources(NorvesThirdParty_Dav1d PRIVATE "${DAV1D_SRC}/x86/cpu.c")

    set(asm_names cpuid lf_mask msac pal refmvs)
    foreach(isa IN ITEMS sse avx2 avx512)
        foreach(kernel IN ITEMS cdef filmgrain ipred itx loopfilter looprestoration mc)
            list(APPEND asm_names "${kernel}_${isa}" "${kernel}16_${isa}")
        endforeach()
    endforeach()

    # Visual Studio と Ninja のどちらでも NASM を直接呼び、構成別に出力する。
    set(asm_dir "${CMAKE_CURRENT_BINARY_DIR}/asm/$<CONFIG>")
    foreach(name IN LISTS asm_names)
        set(source "${DAV1D_SRC}/x86/${name}.asm")
        set(object "${asm_dir}/${name}.obj")
        add_custom_command(
            OUTPUT "${object}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${asm_dir}"
            COMMAND "${NORVES_DAV1D_NASM_EXECUTABLE}" -f win64
                "-I${DAV1D_SRC}/" "-I${CMAKE_CURRENT_BINARY_DIR}/" -o "${object}" "${source}"
            DEPENDS "${source}" "${CMAKE_CURRENT_BINARY_DIR}/config.asm"
                "${DAV1D_SRC}/ext/x86/x86inc.asm" "${DAV1D_SRC}/x86/filmgrain_common.asm"
            VERBATIM
        )
        set_source_files_properties("${object}" PROPERTIES EXTERNAL_OBJECT TRUE)
        target_sources(NorvesThirdParty_Dav1d PRIVATE "${object}")
    endforeach()
endif()
