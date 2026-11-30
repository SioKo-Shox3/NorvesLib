// 台本が読むカットシーンの進行を共通の一行形式で記録する。
#pragma once

#include "Core/Public/Logging/LogMacros.h"

namespace Game::GameModes
{
    /// 場面名、段名、各キーと値に空白を含めない。キーと値の組は空白で区切る。
    inline void LogCinematicShowcaseMarker(const char* scene, const char* stage, const char* keyValues)
    {
#if NORVES_ENABLE_LOGGING
        const bool bHasValues = keyValues != nullptr && keyValues[0] != '\0';
        LOG_INFO_F("CINEMATIC_SHOWCASE scene=%s stage=%s%s%s", scene, stage, bHasValues ? " " : "",
                   bHasValues ? keyValues : "");
#else
        (void)scene;
        (void)stage;
        (void)keyValues;
#endif
    }
} // namespace Game::GameModes
