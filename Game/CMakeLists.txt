set(MODULE_NAME Game)

# ソースファイルの収集
file(GLOB_RECURSE SOURCE_FILES CONFIGURE_DEPENDS
    *.cpp
    *.h
)

# 起動の入口を除くソースとビルド設定を、Game と Game を組み込む試験で共有する。
# INTERFACE のソースは利用側でコンパイルし、試験専用の定義もそのまま適用する。
list(FILTER SOURCE_FILES EXCLUDE REGEX "/Boot/")
add_library(NorvesGameSources INTERFACE)
target_sources(NorvesGameSources INTERFACE ${SOURCE_FILES})

# Windows アプリケーションの入口は Game だけに含める。
add_executable(${MODULE_NAME} WIN32 Boot/GameBoot.cpp Boot/GameBoot.h)
target_link_libraries(${MODULE_NAME} PRIVATE NorvesGameSources NorvesModule_Physics NorvesModule_AI)
# プロセスの文字コードを UTF-8 にする manifest を埋め込む(関数は根の CMakeLists.txt)。
norves_apply_app_manifest(${MODULE_NAME})

# インクルードパスの設定
target_include_directories(NorvesGameSources
    INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}  # ルートディレクトリを追加
        ${CMAKE_SOURCE_DIR}/Library/ThirdParty/stb  # stb_image.h（ARM分解用）
)

# 各ライブラリコンポーネントへの依存関係を設定
# Memory, FileStream, Random, Math, Thread は Core に統合されたため、Core への依存のみで十分
target_link_libraries(NorvesGameSources
    INTERFACE
        Core
        NorvesModule_Audio
        NorvesModule_Store
        NorvesModule_Cinematic
        NorvesModule_Video
        # モジュールシステム第1段1C-ii: 描画ダミーモジュール lib。--dummy-overlay 時に
        # GameApplicationHandler が RegisterDummyRenderModule を明示参照するため、
        # その自由関数を含む別 static lib をリンク引込する(PUBLIC include で
        # DummyModule/*.h も解決)。フラグ無しでは登録されず seam は no-op。
        NorvesModule_Dummy
        NorvesModule_Physics
        NorvesModule_Gameplay
        NorvesModule_AI
        # Memory # Core に統合されました
        # Random # Core に統合されました
        # FileStream # Core に統合されました
        # Math # Core に統合されました
        # Thread # Core に統合されました
        # RHI # TODO: RHIモジュールはリファクタリング中のため一時的に無効化
)
target_compile_definitions(NorvesGameSources INTERFACE NORVES_GAME_AUDIO)
target_compile_definitions(NorvesGameSources INTERFACE NORVES_GAME_STORE)

# 資産・cook の出力の場所は GEngine の RuntimePaths から実行時に決め、Game にはソースツリーのパスを焼かない。

# Bridge SDK は NORVES_BRIDGE_SDK_DIR が指定された構成だけで組み込む。
#
# Game/Bridge/*.cpp は上の GLOB_RECURSE で常に収集されコンパイルされるが、SDK ヘッダは
# NORVES_BRIDGE_SDK_DIR 設定時のみ利用可能なので、Bridge ソースの SDK 依存部はすべて
# NORVES_BRIDGE_ENABLED でガードしている（L-P2a）。この compile define は SDK 設定時
# のみ付与し、未設定の素の NorvesLib ビルドでは Bridge ソースが空コンパイルされて
# SDK ヘッダを一切要求しないようにする。
if(NORVES_BRIDGE_SDK_DIR)
    target_link_libraries(NorvesGameSources INTERFACE norves_bridge_engine_sdk)
    target_compile_definitions(NorvesGameSources INTERFACE NORVES_BRIDGE_ENABLED)
endif()

# ImGui モジュール(第2段 B-i)。NORVES_ENABLE_IMGUI ON 時のみ別 static lib
# NorvesModule_ImGui を INTERFACE 直リンクし、NORVES_ENABLE_IMGUI を Game TU へ付与する。
# GameApplicationHandler が --imgui ゲート時に RegisterImGuiModule を明示参照することで
# 別 lib の TU がリンクへ引き込まれる(dead-strip 本実証)。OFF 時はリンクも明示 Register
# も行わず、--imgui も未処理=素の NorvesLib ビルドを byte-for-byte 不変に保つ。
if(NORVES_ENABLE_IMGUI)
    target_link_libraries(NorvesGameSources INTERFACE NorvesModule_ImGui)
    # DirectionalLightEditSubRoutine の view が OnImGui で imgui.h / ImGui:: を直接使うため、
    # Game も imgui 本体 lib を直リンクする(NorvesThirdParty_ImGui の PUBLIC include で imgui.h を
    # 解決し、ImGui:: シンボルを引き込む)。NorvesModule_ImGui は imgui を PRIVATE 依存するので
    # Game へは透過しない=ここで明示直リンクが必要。
    target_link_libraries(NorvesGameSources INTERFACE NorvesThirdParty_ImGui)
    target_compile_definitions(NorvesGameSources INTERFACE NORVES_ENABLE_IMGUI)
endif()

if(NORVES_DISTRIBUTION_BUILD)
    install(TARGETS Game RUNTIME DESTINATION . COMPONENT NorvesDistribution)
    install(DIRECTORY "${CMAKE_BINARY_DIR}/stage/" DESTINATION . COMPONENT NorvesDistribution)

    # vulkan-1.dll は GPU ドライバがインストールするため同梱しない。
    if(CMAKE_HOST_WIN32 AND MSVC)
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT NorvesDistribution)
        set(CMAKE_INSTALL_DEBUG_LIBRARIES OFF)
        set(CMAKE_INSTALL_DEBUG_LIBRARIES_ONLY OFF)
        include(InstallRequiredSystemLibraries)
    endif()

    set(NORVES_DISTRIBUTION_NAME "NorvesLib" CACHE STRING "配布する製品の名前")
    set(CPACK_GENERATOR ZIP)
    set(CPACK_PACKAGE_NAME "${NORVES_DISTRIBUTION_NAME}")
    set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${PROJECT_VERSION}")
    # ZIP に FreeType のヘッダやライブラリを含めないよう、インストールする部品を指定する。
    set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};${PROJECT_NAME};NorvesDistribution;/")
    include(CPack)
endif()
