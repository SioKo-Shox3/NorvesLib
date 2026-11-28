// 世界地図のマーカーを集約し、資産の規則と保存された印から表示を決める。
#include "MapMarkerRegistry.h"

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace Game::UI::Map
{
    using NorvesLib::Core::JsonDocument;
    using NorvesLib::Core::JsonValue;
    using NorvesLib::Core::JsonWriter;

    namespace
    {
        bool Fail(Container::String* outError, const Container::String& message)
        {
            if (outError)
            {
                *outError = message;
            }
            return false;
        }

        // 保存形式では ID が JSON のキーになるため、途中に終端文字を含めない。
        bool IsValidId(const Container::String& id)
        {
            return !id.empty() && id.find('\0') == Container::String::npos;
        }

        bool ReadBool(const JsonValue& field, bool& out)
        {
            if (!field.IsValid()) return true;
            if (!field.IsBoolean()) return false;
            out = field.AsBool();
            return true;
        }

        bool ReadRadius(const JsonValue& field, double& out)
        {
            if (!field.IsValid()) return true;
            if (!field.IsNumber() || !std::isfinite(field.AsNumber()) || field.AsNumber() < 0.0) return false;
            out = field.AsNumber();
            return true;
        }

        bool ReadVisibility(const JsonValue& field, MapMarkerVisibility& out)
        {
            if (!field.IsValid()) return true;
            if (!field.IsString()) return false;
            const auto& value = field.AsString();
            if (value == "Hidden") out = MapMarkerVisibility::Hidden;
            else if (value == "Approximate") out = MapMarkerVisibility::Approximate;
            else if (value == "Exact") out = MapMarkerVisibility::Exact;
            else return false;
            return true;
        }

        bool ReadRule(const JsonValue& object, MapMarkerCategoryRule& rule)
        {
            const auto icon = object.FindMember("icon");
            if (icon.IsValid() && !icon.IsString()) return false;
            rule.Icon = icon.AsString();
            return object.IsObject() &&
                   ReadBool(object.FindMember("enabled"), rule.bEnabled) &&
                   ReadVisibility(object.FindMember("initialVisibility"), rule.Initial) &&
                   ReadVisibility(object.FindMember("onRumor"), rule.OnRumor) &&
                   ReadVisibility(object.FindMember("onDiscovered"), rule.OnDiscovered) &&
                   ReadRadius(object.FindMember("approximateRadiusMeters"), rule.ApproximateRadiusMeters) &&
                   ReadRadius(object.FindMember("discoverRadiusMeters"), rule.DiscoverRadiusMeters);
        }

        void OffsetApproximateCenter(MapMarkerView& view)
        {
            uint32_t hash = 2166136261u;
            for (const auto byte : view.Id)
            {
                hash ^= static_cast<uint8_t>(byte);
                hash *= 16777619u;
            }
            const double angle = (hash & 0xffffu) * (2.0 * std::numbers::pi / 65536.0);
            const double distance = view.RadiusMeters * (0.25 + (hash >> 16) * (0.25 / 65535.0));
            const double dx = std::cos(angle) * distance;
            const double dz = std::sin(angle) * distance;
            // 有限な座標の端で加算があふれる軸は、同じ距離だけ内側へ寄せる。
            view.WorldX += std::isfinite(view.WorldX + dx) ? dx : -dx;
            view.WorldZ += std::isfinite(view.WorldZ + dz) ? dz : -dz;
        }
    }

    bool MapMarkerRegistry::LoadRulesFromJsonText(const Container::String& text, Container::String* outError)
    {
        const auto* bytes = reinterpret_cast<const uint8_t*>(text.c_str());
        size_t skip = 0;
        if (text.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            skip = 3;
        }
        JsonDocument document;
        if (!JsonDocument::TryParseUtf8({bytes + skip, text.size() - skip}, document))
        {
            return Fail(outError, "地図マーカーの規則を UTF-8 の JSON として読めません");
        }
        const auto root = document.GetRoot();
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1.0)
        {
            return Fail(outError, "地図マーカーの規則の version には整数の 1 が必要です");
        }
        const auto categories = root.FindMember("categories");
        if (!categories.IsObject()) return Fail(outError, "categories にはオブジェクトが必要です");

        decltype(m_Rules) rules;
        for (size_t i = 0; i < categories.GetObjectSize(); ++i)
        {
            const auto& id = categories.GetMemberName(i);
            MapMarkerCategoryRule rule;
            rule.Id = id;
            if (!IsValidId(id) || !ReadRule(categories.GetMemberValue(i), rule))
            {
                return Fail(outError, "地図マーカーのカテゴリ規則が不正です: " + id);
            }
            if (!rules.emplace(id, std::move(rule)).second)
            {
                return Fail(outError, "地図マーカーのカテゴリが重複しています: " + id);
            }
        }
        m_Rules.swap(rules);
        return true;
    }

    bool MapMarkerRegistry::LoadRulesFromAsset(const Container::String& assetPath, Container::String* outError)
    {
        const auto result = NorvesLib::Core::Asset::AssetFileReader().Read(
            Container::AnsiStringView(assetPath.data(), assetPath.size()));
        if (!result.Succeeded() || result.Blob.GetSize() == 0)
        {
            return Fail(outError, "地図マーカーの規則を読み込めません: " + assetPath);
        }
        Container::String text;
        text.append(reinterpret_cast<const char*>(result.Blob.GetData()), result.Blob.GetSize());
        return LoadRulesFromJsonText(text, outError);
    }

    const MapMarkerCategoryRule* MapMarkerRegistry::FindRule(const Container::String& categoryId) const
    {
        const auto it = m_Rules.find(categoryId);
        return it == m_Rules.end() ? nullptr : &it->second;
    }

    void MapMarkerRegistry::RefreshFrom(const IMapMarkerSource& source)
    {
        const Container::String name = source.GetSourceName();
        Container::VariableArray<MapMarkerDesc> incoming;
        source.CollectMarkers(incoming);

        auto it = std::find_if(m_Sources.begin(), m_Sources.end(),
                               [&](const MarkerSource& entry) { return entry.Name == name; });
        if (it == m_Sources.end())
        {
            m_Sources.push_back({name, {}});
            it = m_Sources.end() - 1;
        }
        for (const auto& id : it->Ids) m_Markers.erase(id);
        it->Ids.clear();

        for (auto& marker : incoming)
        {
            if (!IsValidId(marker.Id))
            {
                NORVES_LOG_WARNING("MapMarker", "供給元 %s のマーカー ID が不正です", name.c_str());
                continue;
            }
            if (!std::isfinite(marker.WorldX) || !std::isfinite(marker.WorldZ) ||
                !std::isfinite(marker.YawDegrees) || !std::isfinite(marker.DiscoverRadiusMeters))
            {
                NORVES_LOG_WARNING("MapMarker", "マーカー %s の座標、向き、または発見半径が有限ではありません", marker.Id.c_str());
                continue;
            }
            if (marker.Id == PlayerMarkerId || m_Markers.contains(marker.Id))
            {
                NORVES_LOG_WARNING("MapMarker", "供給元 %s のマーカー ID %s は既に使用されています", name.c_str(), marker.Id.c_str());
                continue;
            }
#if NORVES_ENABLE_LOGGING
            if (!FindRule(marker.Category) && m_WarnedCategories.insert(marker.Category).second)
            {
                NORVES_LOG_WARNING("MapMarker", "地図マーカーのカテゴリ %s が未定義です", marker.Category.c_str());
            }
#endif
            it->Ids.push_back(marker.Id);
            m_Markers.emplace(it->Ids.back(), std::move(marker));
        }
    }

    void MapMarkerRegistry::RemoveSource(const char* sourceName)
    {
        const auto it = std::find_if(m_Sources.begin(), m_Sources.end(),
                                     [&](const MarkerSource& entry) { return entry.Name == sourceName; });
        if (it == m_Sources.end()) return;
        for (const auto& id : it->Ids) m_Markers.erase(id);
        m_Sources.erase(it);
    }

    void MapMarkerRegistry::SetPlayer(double worldX, double worldZ, double yawDegrees)
    {
        if (!std::isfinite(worldX) || !std::isfinite(worldZ) || !std::isfinite(yawDegrees))
        {
            NORVES_LOG_WARNING("MapMarker", "プレイヤーの座標または向きが有限ではありません");
            return;
        }
        m_Player.Id = PlayerMarkerId;
        m_Player.Category = MapMarkerCategory::Player;
        m_Player.WorldX = worldX;
        m_Player.WorldZ = worldZ;
        m_Player.YawDegrees = yawDegrees;
    }

    void MapMarkerRegistry::ClearPlayer()
    {
        m_Player = {};
    }

    uint32_t MapMarkerRegistry::UpdateDiscovery(double playerWorldX, double playerWorldZ)
    {
        if (!std::isfinite(playerWorldX) || !std::isfinite(playerWorldZ)) return 0;
        uint32_t count = 0;
        for (const auto& [id, marker] : m_Markers)
        {
            if (marker.Category == MapMarkerCategory::Player || IsDiscovered(id)) continue;
            double radius = marker.DiscoverRadiusMeters;
            if (radius < 0.0)
            {
                const auto* rule = FindRule(marker.Category);
                radius = rule ? rule->DiscoverRadiusMeters : 0.0;
            }
            if (radius > 0.0 && std::hypot(marker.WorldX - playerWorldX, marker.WorldZ - playerWorldZ) <= radius)
            {
                MarkDiscovered(id);
                ++count;
            }
        }
        return count;
    }

    void MapMarkerRegistry::MarkDiscovered(const Container::String& markerId)
    {
        if (!IsValidId(markerId)) return;
        auto& progress = m_Progress[markerId];
        if (!progress.bDiscovered)
        {
            progress.bDiscovered = true;
            m_bProgressDirty = true;
        }
    }

    void MapMarkerRegistry::MarkRumored(const Container::String& markerId)
    {
        if (!IsValidId(markerId)) return;
        auto& progress = m_Progress[markerId];
        if (!progress.bRumored)
        {
            progress.bRumored = true;
            m_bProgressDirty = true;
        }
    }

    MapMarkerRegistry::MarkerProgress MapMarkerRegistry::GetProgress(const Container::String& id) const
    {
        const auto it = m_Progress.find(id);
        return it == m_Progress.end() ? MarkerProgress{} : it->second;
    }

    bool MapMarkerRegistry::IsDiscovered(const Container::String& markerId) const
    {
        return GetProgress(markerId).bDiscovered;
    }

    bool MapMarkerRegistry::IsRumored(const Container::String& markerId) const
    {
        return GetProgress(markerId).bRumored;
    }

    MapMarkerVisibility MapMarkerRegistry::GetVisibility(const MapMarkerCategoryRule* rule, const MarkerProgress& progress) const
    {
        if (!rule || !rule->bEnabled) return MapMarkerVisibility::Hidden;
        auto visibility = rule->Initial;
        if (progress.bRumored) visibility = std::max(visibility, rule->OnRumor);
        if (progress.bDiscovered) visibility = std::max(visibility, rule->OnDiscovered);
        return visibility;
    }

    MapMarkerVisibility MapMarkerRegistry::ResolveVisibility(const Container::String& markerId) const
    {
        if (markerId == PlayerMarkerId && !m_Player.Id.empty())
        {
            return GetVisibility(FindRule(m_Player.Category), GetProgress(markerId));
        }
        const auto it = m_Markers.find(markerId);
        if (it == m_Markers.end()) return MapMarkerVisibility::Hidden;
        return GetVisibility(FindRule(it->second.Category), GetProgress(markerId));
    }

    void MapMarkerRegistry::CollectVisible(Container::VariableArray<MapMarkerView>& out) const
    {
        out.clear();
        const auto append = [&](const MapMarkerDesc& marker)
        {
            const auto* rule = FindRule(marker.Category);
            const auto progress = GetProgress(marker.Id);
            const auto visibility = GetVisibility(rule, progress);
            if (visibility == MapMarkerVisibility::Hidden) return;

            auto& view = out.emplace_back();
            view.Id = marker.Id;
            view.Category = marker.Category;
            view.Icon = marker.Icon.empty() ? rule->Icon : marker.Icon;
            view.LabelKey = marker.LabelKey;
            view.WorldX = marker.WorldX;
            view.WorldZ = marker.WorldZ;
            view.YawDegrees = marker.YawDegrees;
            view.Visibility = visibility;
            view.bDiscovered = progress.bDiscovered;
            if (visibility == MapMarkerVisibility::Approximate)
            {
                view.RadiusMeters = rule->ApproximateRadiusMeters;
                OffsetApproximateCenter(view);
            }
        };
        for (const auto& source : m_Sources)
        {
            for (const auto& id : source.Ids) append(m_Markers.find(id)->second);
        }
        if (!m_Player.Id.empty()) append(m_Player);
    }

    void MapMarkerRegistry::WriteProgressJsonFields(JsonWriter& writer) const
    {
        writer.BeginObject("markers");
        for (const auto& [id, progress] : m_Progress)
        {
            writer.BeginObject(id.c_str());
            if (progress.bDiscovered) writer.WriteBool("discovered", true);
            if (progress.bRumored) writer.WriteBool("rumored", true);
            writer.EndObject();
        }
        writer.EndObject();
    }

    bool MapMarkerRegistry::ReadProgressJson(const JsonValue& object, Container::String* outError)
    {
        if (!object.IsObject()) return Fail(outError, "地図の進捗にはオブジェクトが必要です");
        const auto markers = object.FindMember("markers");
        if (markers.IsValid() && !markers.IsObject()) return Fail(outError, "markers にはオブジェクトが必要です");

        decltype(m_Progress) candidate;
        for (size_t i = 0; i < markers.GetObjectSize(); ++i)
        {
            const auto& id = markers.GetMemberName(i);
            const auto entry = markers.GetMemberValue(i);
            MarkerProgress progress;
            if (!IsValidId(id) || !entry.IsObject() ||
                !ReadBool(entry.FindMember("discovered"), progress.bDiscovered) ||
                !ReadBool(entry.FindMember("rumored"), progress.bRumored))
            {
                return Fail(outError, "地図マーカーの進捗が不正です: " + id);
            }
            if (progress.bDiscovered || progress.bRumored) candidate[id] = progress;
        }
        if (candidate != m_Progress)
        {
            m_Progress.swap(candidate);
            m_bProgressDirty = true;
        }
        return true;
    }

    void MapMarkerRegistry::ClearProgress()
    {
        if (!m_Progress.empty())
        {
            m_Progress.clear();
            m_bProgressDirty = true;
        }
    }

    bool MapMarkerRegistry::IsProgressDirty() const
    {
        return m_bProgressDirty;
    }

    void MapMarkerRegistry::ClearProgressDirty()
    {
        m_bProgressDirty = false;
    }
}
