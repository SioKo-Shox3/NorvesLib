# zstd の圧縮・展開処理を独立した静的ライブラリにまとめる。
# Core と Tools/AssetCook がリンクする。取り込んだファイルと出所は UPSTREAM.json に記録している。
set(ZSTD_UPSTREAM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/upstream")

add_library(NorvesThirdParty_Zstd STATIC
    ${ZSTD_UPSTREAM_DIR}/common/debug.c
    ${ZSTD_UPSTREAM_DIR}/common/entropy_common.c
    ${ZSTD_UPSTREAM_DIR}/common/error_private.c
    ${ZSTD_UPSTREAM_DIR}/common/fse_decompress.c
    ${ZSTD_UPSTREAM_DIR}/common/pool.c
    ${ZSTD_UPSTREAM_DIR}/common/threading.c
    ${ZSTD_UPSTREAM_DIR}/common/xxhash.c
    ${ZSTD_UPSTREAM_DIR}/common/zstd_common.c
    ${ZSTD_UPSTREAM_DIR}/compress/fse_compress.c
    ${ZSTD_UPSTREAM_DIR}/compress/hist.c
    ${ZSTD_UPSTREAM_DIR}/compress/huf_compress.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_compress.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_compress_literals.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_compress_sequences.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_compress_superblock.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_double_fast.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_fast.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_lazy.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_ldm.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_opt.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstd_preSplit.c
    ${ZSTD_UPSTREAM_DIR}/compress/zstdmt_compress.c
    ${ZSTD_UPSTREAM_DIR}/decompress/huf_decompress.c
    ${ZSTD_UPSTREAM_DIR}/decompress/zstd_ddict.c
    ${ZSTD_UPSTREAM_DIR}/decompress/zstd_decompress.c
    ${ZSTD_UPSTREAM_DIR}/decompress/zstd_decompress_block.c
)
target_include_directories(NorvesThirdParty_Zstd PUBLIC ${ZSTD_UPSTREAM_DIR})
target_compile_definitions(NorvesThirdParty_Zstd PRIVATE
    ZSTD_DISABLE_ASM=1
    ZSTD_LEGACY_SUPPORT=0
)
set_target_properties(NorvesThirdParty_Zstd PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON
    FOLDER "Library/ThirdParty"
)
if(MSVC)
    target_compile_options(NorvesThirdParty_Zstd PRIVATE /w)
endif()
