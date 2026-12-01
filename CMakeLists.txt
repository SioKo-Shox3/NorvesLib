cmake_minimum_required(VERSION 3.14)
project(NorvesLib VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Windows環境でのmin/maxマクロを無効化
if(WIN32)
    add_definitions(-DNOMINMAX)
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
