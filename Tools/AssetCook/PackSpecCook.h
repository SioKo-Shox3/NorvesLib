#pragma once

namespace NorvesLib::Tools::AssetCook
{
    // 引数に --pack-spec があれば処理し、終了コードを返す。
    bool RunPackSpecCommand(int argc, const char* const* argv, int& exitCode);
} // namespace NorvesLib::Tools::AssetCook
