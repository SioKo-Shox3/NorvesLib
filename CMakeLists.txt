cmake_minimum_required(VERSION 3.14)
project(NorvesLib VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Windows環境でのmin/maxマクロを無効化
if(WIN32)
    add_definitions(-DNOMINMAX)
endif()

# MSVC の Release・MinSizeRel でも PDB を出す(クラッシュダンプのシンボル解決のため。PDB はコードの振る舞いを変えない)。
# /DEBUG は /OPT の既定を NOREF・NOICF に変えるので、REF・ICF を明示して生成のコードを変えない。
# FULL で PDB を自己完結にし、/PDBALTPATH で exe に記録する PDB のパスをファイル名だけにしてビルド機のパスを残さない。
# VS の生成器は % を %% に逃がして %_PDB% が展開されないので、MSBuild の $(TargetName) で PDB のファイル名を渡す。
if(MSVC)
    if(CMAKE_GENERATOR MATCHES "^Visual Studio")
        set(_norves_pdb_alt_path "$(TargetName).pdb")
    else()
        set(_norves_pdb_alt_path "%_PDB%")
    endif()
    foreach(_norves_config RELEASE MINSIZEREL)
        string(APPEND CMAKE_C_FLAGS_${_norves_config} " /Zi")
        string(APPEND CMAKE_CXX_FLAGS_${_norves_config} " /Zi")
        string(APPEND CMAKE_EXE_LINKER_FLAGS_${_norves_config} " /DEBUG:FULL /OPT:REF /OPT:ICF /PDBALTPATH:${_norves_pdb_alt_path}")
    endforeach()
endif()

# 実行ファイルが共有するアプリケーション マニフェスト(ANSI コードページを UTF-8 にし、長いパスを許す)。
# 中身と理由は Docs/Architecture/TextEncodingAndPaths.md の「実行ファイルのマニフェスト」。
set(NORVES_APP_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/Library/Core/Resources/NorvesApp.manifest")

# norves_apply_app_manifest(<target>): MSVC のときだけ <target> に NorvesApp.manifest を埋め込む。
# 付けないターゲットは、この関数を呼ぶより前にターゲットの属性 NORVES_SKIP_APP_MANIFEST を真にする。
function(norves_apply_app_manifest target)
    if(NOT MSVC)
        return()
    endif()
    get_target_property(skip_app_manifest ${target} NORVES_SKIP_APP_MANIFEST)
    if(skip_app_manifest)
        return()
    endif()
    target_sources(${target} PRIVATE "${NORVES_APP_MANIFEST}")
    # リンカーが作る UAC の断片を止め、実行の権限は manifest の trustInfo だけで決める。
    target_link_options(${target} PRIVATE /MANIFESTUAC:NO)
endfunction()

if(NORVES_DISTRIBUTION_BUILD)
    # 部品を指定せずにインストールしたときも FreeType の開発用ファイルを除く。
    set(SKIP_INSTALL_ALL ON)

    if(MSVC)
        string(APPEND CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO " /PDBALTPATH:${_norves_pdb_alt_path}")

        # __FILE__ からソースツリーのパスを取り除く。MASM には渡さない。
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/clang:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.>")
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            # 引用符の直前にバックスラッシュが来ないよう、末尾の区切りは付けない。
            file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" _norves_source_path)
            add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${_norves_source_path}>")
        endif()
    endif()
endif()

# NorvesLibライブラリ
add_subdirectory(Library)

# ツール
add_subdirectory(Tools)

# NorvesEditor Bridge engine SDK (Workstream L-P1, opt-in via cache var).
# Empty by default => a normal NorvesLib build is byte-for-byte unaffected.
set(NORVES_BRIDGE_SDK_DIR "" CACHE PATH "Path to the NorvesEditor bridge/cpp tree to embed the Bridge engine SDK (empty = disabled)")
if(NORVES_BRIDGE_SDK_DIR)
    # Embed the SDK without its examples/tests (L-P0 options). Set as normal
    # vars BEFORE add_subdirectory so the SDK option() picks them up (CMP0077 NEW).
    set(NORVES_BRIDGE_BUILD_EXAMPLES OFF)
    set(NORVES_BRIDGE_BUILD_TESTS OFF)
    add_subdirectory(${NORVES_BRIDGE_SDK_DIR} ${CMAKE_BINARY_DIR}/bridge_sdk)
endif()

# Gameアプリケーション
add_subdirectory(Game)
