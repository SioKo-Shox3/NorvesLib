#pragma once

#include "Core/Public/Container/String.h"

namespace NorvesLib::Core::Rendering
{
    struct CapturedFrame;
} // namespace NorvesLib::Core::Rendering

namespace Game::Debug
{
    /**
     * @brief HDR の BackBuffer は線形 RGB の EXR、それ以外の対応画像は不透明の RGBA8 PNG として保存する。
     * @param writtenPath 実際の保存先を返す。失敗時もログ用に書き込みを試みたパスを返す。
     * @return 画像を書き込めたら true
     */
    bool SaveCapturedFrameImage(const NorvesLib::Core::Rendering::CapturedFrame& frame,
                                const NorvesLib::Core::Container::String& path,
                                NorvesLib::Core::Container::String* writtenPath = nullptr);
} // namespace Game::Debug
