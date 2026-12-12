// 発見済みの格子とマーカーの印をゲームの進行データに保存し、読み戻す。
#pragma once

#include "Core/Public/Container/String.h"

namespace Game::Save
{
    struct ProgressSaveData;
}

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;
    class DiscoveredGrid;
    class MapMarkerRegistry;

    // 格子と印を UTF-8 の JSON にまとめて Progress.MapMask を置き換える。未初期化の格子では out を保って失敗する。
    // 両方の変更フラグは、呼び出し側が実際の保存に成功した後で下ろす。
    bool WriteMapProgress(const DiscoveredGrid& grid, const MapMarkerRegistry& markers, Game::Save::ProgressSaveData& out,
                          Container::String* outError = nullptr);

    // 格子と印を一緒に復元する。空の MapMask は全て未発見として扱い、噂の印も消す。
    // 成功時は両方の変更フラグを下ろし、失敗時は格子・印・変更フラグを保つ。
    bool ReadMapProgress(const Game::Save::ProgressSaveData& data, DiscoveredGrid& grid, MapMarkerRegistry& markers,
                         Container::String* outError = nullptr);
}
