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
