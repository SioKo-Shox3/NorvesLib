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

# 既定のテクスチャの asset root。CookAssets 対象が build/CookedAssets/ へクック済みを焼く。
# 無い間は従来どおり Assets/ のばらの元画像を読む。--texture-asset-root で上書きできる。
string(REPLACE "\\" "/" NORVES_COOKED_ASSET_DIR "${CMAKE_BINARY_DIR}/CookedAssets")
string(REPLACE "\\" "/" NORVES_SOURCE_ASSET_DIR "${CMAKE_SOURCE_DIR}/Assets")
target_compile_definitions(NorvesGameSources INTERFACE
    NORVES_COOKED_ASSET_DIR="${NORVES_COOKED_ASSET_DIR}"
    NORVES_SOURCE_ASSET_DIR="${NORVES_SOURCE_ASSET_DIR}"
)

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

# Game のソースと実行時の文字コードを Core と同じ UTF-8 にそろえる。
if(MSVC)
    target_compile_options(NorvesGameSources INTERFACE $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()
