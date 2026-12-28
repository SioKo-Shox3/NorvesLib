// 草の種別表と踏み倒しの形の調整項目を登録し、変更を草の場と押し形へ反映する。
#include "Debug/GrassTuning.h"

#include "Core/Public/Component/WorldFieldInteractorComponent.h"
#include "Core/Public/Debug/TuningRegistry.h"
#include "Core/Public/Engine/Engine.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Asset/AssetFileReader.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Component/GrassFieldComponent.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Vegetation/GrassField.h"
#include "Core/Public/Vegetation/Vegetation.h"
#include <utility>
#endif

namespace Game::Debug
{
    using namespace NorvesLib::Core;

    namespace
    {
        // CreateRunningBody は太い形を先に並べる。
        constexpr size_t WideCount = 2;
        constexpr size_t ShapeCount = WideCount + 4;
    } // 無名名前空間

    void GrassTuning::Register([[maybe_unused]] Component::GrassFieldComponent& field,
                               Component::WorldFieldInteractorComponent* interactor)
    {
        if (!Engine::GEngine || !m_Groups.empty())
        {
            return;
        }

        if (interactor)
        {
            RegisterTrample(*interactor);
        }
#if NORVES_BUILD_DEVELOPMENT
        RegisterSpecies(field);
#endif
    }

    void GrassTuning::Unregister()
    {
        if (auto* engine = Engine::GEngine)
        {
            for (auto* group : m_Groups)
            {
                engine->GetTuningRegistry().UnregisterGroup(group);
            }
        }
        m_Groups.clear();
        m_Trample = {};
        m_AppliedTrample = {};
#if NORVES_BUILD_DEVELOPMENT
        m_Field = nullptr;
        m_Species.clear();
        m_CommonDryness = {};
        m_AppliedSpecies = {};
#endif
    }

    void GrassTuning::RegisterTrample(Component::WorldFieldInteractorComponent& interactor)
    {
        const auto& shapes = interactor.GetShapes();
        if (shapes.Size() != ShapeCount)
        {
            return;
        }

        auto* group = Engine::GEngine->GetTuningRegistry().RegisterGroup("grass_trample");
        if (!group)
        {
            return;
        }

        m_Groups.push_back(group);
        m_Trample = {shapes.Get(0)->Radius, shapes.Get(WideCount)->Radius, shapes.Get(0)->Strength};
        m_AppliedTrample = m_Trample;
        group->SetLabel("草の踏み倒し");
        group->Float("wideRadiusMeters", &m_Trample.WideRadiusMeters, 0, 2, "m", "太い形の半径");
        group->Float("narrowRadiusMeters", &m_Trample.NarrowRadiusMeters, 0, 2, "m", "細い形の半径");
        group->Float("strength", &m_Trample.Strength, 0, 1, {}, "踏み倒す強さ");
        group->SetChangedHandler([this, &interactor]
        {
            const auto original = interactor.GetShapes();
            if (original.Size() != ShapeCount)
            {
                m_Trample = m_AppliedTrample;
                return false;
            }
            for (size_t i = 0; i < ShapeCount; ++i)
            {
                auto shape = *original.Get(i);
                shape.Radius = i < WideCount ? m_Trample.WideRadiusMeters : m_Trample.NarrowRadiusMeters;
                shape.Strength = m_Trample.Strength;
                if (!interactor.SetShape(i, shape))
                {
                    for (size_t j = 0; j < i; ++j)
                    {
                        interactor.SetShape(j, *original.Get(j));
                    }
                    m_Trample = m_AppliedTrample;
                    return false;
                }
            }
            m_AppliedTrample = m_Trample;
            return true;
        });
    }

#if NORVES_BUILD_DEVELOPMENT
    using namespace Vegetation;
    using Container::String;

    namespace
    {
        // 登録と再読込で同じ欄を使い、色や描画距離などは場が持つ値を保つ。
        struct SpeciesField
        {
            const char* Name;
            float GrassSpecies::*Member;
            const char* Label;
            float Min = 0;
            float Max = 1;
            const char* Unit = "";
        };

        constexpr SpeciesField SpeciesFields[] = {
            {"heightMinMeters", &GrassSpecies::HeightMinMeters, "最小の草丈", 0, 3, "m"},
            {"heightMaxMeters", &GrassSpecies::HeightMaxMeters, "最大の草丈", 0, 3, "m"},
            {"bladeWidthMeters", &GrassSpecies::BladeWidthMeters, "葉の幅", 0.001f, 0.05f, "m"},
            {"bend", &GrassSpecies::Bend, "曲がり具合"},
            {"stiffness", &GrassSpecies::Stiffness, "硬さ"},
            {"windResponse", &GrassSpecies::WindResponse, "風による揺れ"},
            {"roughness", &GrassSpecies::Roughness, "表面の粗さ"},
            {"wetRoughness", &GrassSpecies::WetRoughness, "濡れたときの粗さ"},
            {"wetDroop", &GrassSpecies::WetDroop, "濡れたときのしなだれ"},
            {"bladesPerSquareMeter", &GrassSpecies::BladesPerSquareMeter, "草の密度", 0, 2000, "本/m²"}
        };

        bool ParseSpecies(Container::Span<const uint8_t> bytes, GrassSpeciesTable& table)
        {
            const size_t offset = bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF ? 3 : 0;
            if (bytes.size() == offset)
            {
                return false;
            }
            String json;
            json.append(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);
            return TryParseGrassSpeciesTable(json, table);
        }

        const GrassSpecies* FindSpecies(const GrassSpeciesTable& table, const String& name)
        {
            const GrassSpecies* match = nullptr;
            for (const auto& species : table.GetAll())
            {
                if (species.Name != name)
                {
                    continue;
                }
                if (match)
                {
                    return nullptr;
                }
                match = &species;
            }
            return match;
        }
    } // 無名名前空間

    void GrassTuning::RegisterSpecies(Component::GrassFieldComponent& component)
    {
        auto& engine = *Engine::GEngine;
        auto* field = engine.GetVegetation().GetGrassField();
        const auto assets = engine.GetTerrainSystem().GetAssetSystem();
        if (!field || field->GetSpeciesTable().GetCount() == 0 || Container::IsNull(assets))
        {
            return;
        }

        const auto& looseRoot = assets->GetLooseAssetRoot();
        const auto& root = looseRoot.empty() ? NorvesLib::Core::GEngine.GetRuntimePaths().GetAssetRoot() : looseRoot;
        const auto path = Asset::AssetPath::Normalize(component.GetSpeciesTablePath(), root);
        if (!path.HasResolvedPath())
        {
            return;
        }

        m_Field = field;
        m_AppliedSpecies = field->GetSpeciesTable();
        m_CommonDryness = m_AppliedSpecies.GetCommonDryness();
        // 登録後は配列を伸ばさず、再読込でも要素ごとに値を戻す。
        m_Species = m_AppliedSpecies.GetAll();
        NorvesLib::Debug::TuningSource source;
        source.Path = path.GetResolvedPath();
        source.Validate = [](Container::Span<const uint8_t> bytes)
        {
            GrassSpeciesTable table;
            return ParseSpecies(bytes, table);
        };
        source.Reload = [this, file = source.Path]
        {
            const auto read = Asset::AssetFileReader().Read(file);
            GrassSpeciesTable table;
            return read.Succeeded() && ParseSpecies(read.Blob.GetSpan(), table) && ApplySpecies(false, &table);
        };

        auto& registry = engine.GetTuningRegistry();
        const auto registerGroup = [&](const String& name, const String& label, bool bDryness, auto registerItems)
        {
            // 登録簿が名前の文字種・長さ・重複を検査し、登録できない名前を警告する。
            auto* group = registry.RegisterGroup(name, source);
            if (!group)
            {
                return;
            }
            m_Groups.push_back(group);
            group->SetLabel(label);
            registerItems(*group);
            group->SetChangedHandler([this, bDryness]
            {
                if (ApplySpecies(bDryness))
                {
                    return true;
                }
                RestoreSpecies();
                return false;
            });
        };

        registerGroup("grass_dryness", "草の枯れ方", true, [this](auto& group)
        {
            for (const auto& item : GrassDrynessFields)
            {
                group.Float(item.Name, &(m_CommonDryness.*item.Member), 0, 1, {}, item.Label)
                    .Key(String("dryness.") + item.Name);
            }
        });
        for (auto& species : m_Species)
        {
            if (species.Name.empty())
            {
                LOG_WARNING("GRASS_TUNING_SKIPPED 種別名が空のため草の調整項目を登録できません");
                continue;
            }
            // 種別名が dryness や trample でも共通のグループ名と重ならないよう、種別の接頭辞をハイフンで区切る。
            registerGroup("grass-" + species.Name, "草 " + species.Name, false, [&species](auto& group)
            {
                const String prefix = "species" + NorvesLib::Debug::TuningGroup::MakeSelector("name", species.Name) + ".";
                for (const auto& item : SpeciesFields)
                {
                    group.Float(item.Name, &(species.*item.Member), item.Min, item.Max, item.Unit, item.Label)
                        .Key(prefix + item.Name);
                }
            });
        }
    }

    void GrassTuning::RestoreSpecies()
    {
        m_CommonDryness = m_AppliedSpecies.GetCommonDryness();
        for (size_t i = 0; i < m_Species.size(); ++i)
        {
            m_Species[i] = m_AppliedSpecies.GetAll()[i];
        }
    }

    bool GrassTuning::ApplySpecies(bool bDryness, const GrassSpeciesTable* reloaded)
    {
        auto* engine = Engine::GEngine;
        if (!engine || engine->GetVegetation().GetGrassField() != m_Field)
        {
            return false;
        }

        const auto& previous = m_AppliedSpecies.GetCommonDryness();
        auto common = bDryness ? m_CommonDryness : previous;
        if (reloaded)
        {
            // 枯れ色は共通値も種別ごとの値も登録時のまま保つ。
            for (const auto& item : GrassDrynessFields)
            {
                common.*item.Member = reloaded->GetCommonDryness().*item.Member;
            }
        }

        // 表の添字が種別 ID なので、ファイルの並びにかかわらず元の順で組み立てる。
        GrassSpeciesTable next(common);
        for (const auto& edited : m_Species)
        {
            GrassSpecies species = edited;
            if (reloaded)
            {
                const auto* match = FindSpecies(*reloaded, edited.Name);
                if (!match)
                {
                    return false;
                }
                for (const auto& item : SpeciesFields)
                {
                    species.*item.Member = match->*item.Member;
                }
                species.DrynessOverrideMask = match->DrynessOverrideMask;
                for (const auto& item : GrassDrynessFields)
                {
                    species.Dryness.*item.Member = match->Dryness.*item.Member;
                }
            }
            else if (bDryness)
            {
                for (const auto& item : GrassDrynessFields)
                {
                    if ((species.DrynessOverrideMask & item.OverrideBit) == 0 &&
                        common.*item.Member != previous.*item.Member)
                    {
                        species.Dryness.*item.Member = common.*item.Member;
                    }
                }
            }
            if (species.HeightMinMeters > species.HeightMaxMeters || !next.Add(species))
            {
                return false;
            }
        }

        m_Field->SetSpeciesTable(next);
        engine->GetVegetation().PublishRenderData(engine->GetRenderWorld());
        m_AppliedSpecies = std::move(next);
        if (reloaded || bDryness)
        {
            RestoreSpecies();
        }
        if (reloaded)
        {
            // 枯れ方と全種別は同じ表から一度に読み直す。
            for (auto* group : m_Groups)
            {
                group->MarkLoaded();
            }
        }
        return true;
    }
#endif
} // 名前空間 Game::Debug
