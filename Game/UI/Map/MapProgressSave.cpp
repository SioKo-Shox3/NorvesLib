// 発見済みの格子とマーカーの印を一つの JSON にまとめ、保存値と相互変換する。
#include "MapProgressSave.h"

#include "DiscoveredGrid.h"
#include "MapMarkerRegistry.h"
#include "Game/Save/ProgressSaveData.h"
#include "Core/Public/Text/JsonDocument.h"
#include "Core/Public/Text/JsonWriter.h"
#include <exception>
#include <new>
#include <utility>

namespace Game::UI::Map
{
    namespace
    {
        bool Fail(Container::String* outError, const char* message)
        {
            if (outError)
            {
                try
                {
                    *outError = message;
                }
                catch (const std::bad_alloc&)
                {
                    outError->clear();
                }
            }
            return false;
        }
    }

    bool WriteMapProgress(const DiscoveredGrid& grid, const MapMarkerRegistry& markers, Game::Save::ProgressSaveData& out,
                          Container::String* outError)
    try
    {
        if (!grid.IsInitialized())
        {
            return Fail(outError, "地図を保存するには格子を初期化してください。");
        }
        NorvesLib::Core::JsonWriter writer;
        writer.BeginObject();
        grid.WriteJsonFields(writer);
        markers.WriteProgressJsonFields(writer);
        writer.EndObject();
        if (!writer.IsComplete())
        {
            return Fail(outError, "地図の進みを JSON に書き込めません。");
        }

        const Container::String text = writer.ToString();
        out.Progress.MapMask.assign(text.begin(), text.end());
        if (outError) outError->clear();
        return true;
    }
    catch (const std::exception&)
    {
        return Fail(outError, "地図の保存用データを確保できません。");
    }

    bool ReadMapProgress(const Game::Save::ProgressSaveData& data, DiscoveredGrid& grid, MapMarkerRegistry& markers,
                         Container::String* outError)
    try
    {
        const auto& bytes = data.Progress.MapMask;
        if (bytes.empty())
        {
            grid.Clear();
            markers.ClearProgress();
        }
        else
        {
            NorvesLib::Core::JsonDocument document;
            if (!NorvesLib::Core::JsonDocument::TryParseUtf8(bytes, document))
            {
                return Fail(outError, "地図の進みを UTF-8 の JSON として読み込めません。");
            }
            const auto root = document.GetRoot();
            if (!root.IsObject())
            {
                return Fail(outError, "地図の進みには JSON オブジェクトを指定してください。");
            }

            DiscoveredGrid candidate = grid;
            if (!candidate.ReadJson(root, outError) || !markers.ReadProgressJson(root, outError))
            {
                return false;
            }
            grid = std::move(candidate);
        }
        grid.ClearDirty();
        markers.ClearProgressDirty();
        if (outError) outError->clear();
        return true;
    }
    catch (const std::exception&)
    {
        return Fail(outError, "地図の読み込み用データを確保できません。");
    }
}
