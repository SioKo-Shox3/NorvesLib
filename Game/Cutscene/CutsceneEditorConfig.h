// ImGui を使える開発ビルドでだけカットシーンの編集を有効にする。
#pragma once
#include "Core/Public/Debug/DebugConfig.h"

#if defined(NORVES_ENABLE_IMGUI) && NORVES_BUILD_DEVELOPMENT
#define NORVES_CUTSCENE_EDITOR 1
#else
#define NORVES_CUTSCENE_EDITOR 0
#endif
