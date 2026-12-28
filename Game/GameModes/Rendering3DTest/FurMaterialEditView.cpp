#if defined(NORVES_ENABLE_IMGUI)

// 材質の値は変更時に反映し、スキンごとの上書きは画面を外すときに戻す。
#include "FurMaterialEditView.h"
#include "Rendering3DTestData.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Component/FurCoatComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Object/ObjectCast.h"
#include "Core/Public/Object/World.h"
#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::Rendering;

    namespace
    {
        using Skin = Component::SkinnedMeshComponent;

        void CollectSkins(const Entity& entity, VariableArray<Skin*>& skins)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }
            for (auto* inner : entity.GetInners())
            {
                if (auto* skin = CastTo<Skin>(inner))
                {
                    if (!skin->IsPendingDestroy())
                    {
                        skins.push_back(skin);
                    }
                }
                else if (auto* child = CastTo<Entity>(inner))
                {
                    CollectSkins(*child, skins);
                }
            }
        }

        VariableArray<Skin*> CollectSkins(const World& world)
        {
            VariableArray<Skin*> skins;
            for (auto* root : world.GetRootEntities())
            {
                CollectSkins(*root, skins);
            }
            return skins;
        }

        // 引き継いだ材質では外部からの解除を見分けられないため、個別設定だけを比べる。
        bool IsSlotOverriddenWith(const Skin& skin, uint32_t slot, MaterialHandle expected)
        {
            MaterialHandle current{};
            return skin.TryGetSlotMaterialOverride(slot, current) && current == expected;
        }

        // TickFurCoat が濡れ度を渡すのは、持ち主の最初のスキンだけ。
        Component::FurCoatComponent* FindActiveCoatForSkin(const Skin& skin)
        {
            const auto* owner = skin.GetOwner();
            if (!owner || !owner->IsActiveInHierarchy() || skin.IsPendingDestroy() || owner->GetComponent<Skin>() != &skin)
            {
                return nullptr;
            }
            auto* coat = owner->GetComponent<Component::FurCoatComponent>();
            return coat && !coat->IsPendingDestroy() && coat->IsEnabled() ? coat : nullptr;
        }

        AnsiString SkinLabel(const Skin& skin)
        {
            char id[48];
            std::snprintf(id, sizeof(id), "スキン %llu", skin.GetComponentId());
            AnsiString label(id);
            if (const auto* owner = skin.GetOwner())
            {
                label += "  ";
                label += (*owner->getName()).c_str();
            }
            return label;
        }

        // 変更の有無と操作の終了は別のフレームで届く。
        struct Sliders
        {
            bool bChanged = false;
            bool bFinished = false;

            void Record(bool changed)
            {
                bChanged |= changed;
                bFinished |= ImGui::IsItemDeactivatedAfterEdit();
            }

            void Count(const char* label, uint32_t& value, uint32_t minimum, uint32_t maximum)
            {
                Record(ImGui::SliderScalar(label, ImGuiDataType_U32, &value, &minimum, &maximum, "%u",
                                           ImGuiSliderFlags_AlwaysClamp));
            }

            void Value(const char* label, float& value, float minimum = 0.0f, float maximum = 1.0f,
                       ImGuiSliderFlags flags = 0)
            {
                Record(ImGui::SliderFloat(label, &value, minimum, maximum, "%.4f",
                                          flags | ImGuiSliderFlags_AlwaysClamp));
            }
        };

        constexpr float kPositiveMin = 0.0001f;
        constexpr auto kLog = ImGuiSliderFlags_Logarithmic;

        void DrawCylinderRain(FurDebugScene& scene, Component::FurCoatComponent& coat)
        {
            ImGui::SeparatorText("円筒の毛");
            float rainRate = coat.GetRainRate();
            if (ImGui::SliderFloat("雨量", &rainRate, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            {
                coat.SetRainRate(rainRate);
            }
            bool bOverCylinder = scene.IsRainShelterOverCylinder();
            if (ImGui::Checkbox("雨宿りの体積を円筒に重ねる", &bOverCylinder))
            {
                scene.SetRainShelterOverCylinder(bOverCylinder);
            }
            bool bFrozen = coat.IsWetnessFrozen();
            if (ImGui::Checkbox("濡れ度を固定する", &bFrozen))
            {
                coat.SetWetnessFrozen(bFrozen);
            }
            ImGui::Text("雨の当たり方  %.3f    濡れ度  %.3f", coat.GetRainExposure(), coat.GetWetness());
            ImGui::Separator();
        }

        void DrawShape(Sliders& edit, FurParams& p)
        {
            edit.Count("殻の枚数の上限", p.LayerCount, FurMinLayerCount, FurMaxLayerCount);
            edit.Value("最大長 (m)", p.MaxLengthMeters, kPositiveMin, 1.0f);
            edit.Value("長さの倍率", p.LengthScale, 0.0f, 4.0f);
            edit.Value("密度", p.StrandDensity, kPositiveMin, 65536.0f, kLog);
            edit.Value("毛束の幅", p.ClumpSize, kPositiveMin, 1.0f);
            edit.Value("束ねる強さ", p.ClumpStrength);
            edit.Value("根元の半径", p.RootRadius, kPositiveMin, 1.0f);
            edit.Value("毛先の半径", p.TipRadius);
            edit.Value("細りの指数", p.ThicknessExponent, kPositiveMin, 16.0f, kLog);
            edit.Value("傾き", p.Tilt);
            edit.Value("風への応答", p.WindResponse);
            edit.Value("下毛の赤", p.UndercoatColor[0]);
            edit.Value("下毛の緑", p.UndercoatColor[1]);
            edit.Value("下毛の青", p.UndercoatColor[2]);
            edit.Value("下毛に地色を混ぜる割合", p.UndercoatAlbedoMix);
            edit.Value("根元の明るさ", p.AoRoot);
            edit.Value("遮蔽の指数", p.AoExponent, kPositiveMin, 16.0f, kLog);
        }

        void DrawWetResponse(Sliders& edit, FurParams& p)
        {
            edit.Value("暗くする量", p.WetDarken);
            edit.Value("彩度の低下", p.WetDesaturate);
            edit.Value("粗さの低下", p.WetRoughness);
            edit.Value("光沢の増加", p.WetGloss);
            edit.Value("長さの縮み", p.WetLengthCollapse);
            edit.Value("半径の増加率", p.WetThicken, 0.0f, 4.0f);
            edit.Value("束ねる強さの増加", p.WetClump);
            edit.Value("垂れ下がり", p.WetSag);
        }

        void DrawRegions(Sliders& edit, FurMaterialData& values)
        {
            edit.Count("領域数", values.RegionCount, 0, FurMaxRegionCount);
            for (uint32_t i = 0; i < values.RegionCount; ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::TreeNode("region", "領域 %u", i))
                {
                    auto& r = values.Regions[i];
                    edit.Value("根元の暗さ", r.RootDarkness);
                    edit.Value("毛先の明るさ", r.TipBrightness);
                    edit.Value("長さの倍率", r.LengthScale, 0.0f, 4.0f);
                    edit.Value("太さの倍率", r.ThicknessScale, kPositiveMin, 4.0f);
                    edit.Value("濡れやすさ", r.WetSusceptibility);
                    edit.Value("反射位置のずれ 1 (rad)", r.PrimaryShift, -1.0f, 1.0f);
                    edit.Value("反射位置のずれ 2 (rad)", r.SecondaryShift, -1.0f, 1.0f);
                    edit.Value("反射の指数 1", r.PrimaryExponent, kPositiveMin, 1024.0f, kLog);
                    edit.Value("反射の指数 2", r.SecondaryExponent, kPositiveMin, 1024.0f, kLog);
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }

        void DrawLevels(Sliders& edit, FurParams& p)
        {
            const uint32_t oldCount = p.LodLevelCount;
            edit.Count("距離段の数", p.LodLevelCount, 0, FurMaxLodLevelCount);
            for (uint32_t i = oldCount; i < p.LodLevelCount; ++i)
            {
                if (i == 0)
                {
                    p.LodLevels[i] = {0.0f, p.LayerCount};
                }
                else
                {
                    const auto& previous = p.LodLevels[i - 1];
                    p.LodLevels[i] = {previous.StartDistanceMeters + 1.0f, previous.LayerCount};
                }
            }
            for (uint32_t i = p.LodLevelCount; i < oldCount; ++i)
            {
                p.LodLevels[i] = {};
            }

            ImGui::TextWrapped("100 m を超える開始距離は Ctrl キーを押しながらクリックして入力できます。");
            for (uint32_t i = 0; i < p.LodLevelCount; ++i)
            {
                auto& level = p.LodLevels[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::Text("%u 段目", i + 1);
                // 距離に上限はない。手入力の値も材質側で検査する。
                edit.Record(ImGui::SliderFloat("開始距離 (m)", &level.StartDistanceMeters, 0.0f, 100.0f,
                                               "%.3f", ImGuiSliderFlags_Logarithmic));
                edit.Count("殻の枚数", level.LayerCount, FurMinLayerCount, p.LayerCount);
                ImGui::PopID();
            }
        }
    }

    void FurMaterialEditView::DrawLoad()
    {
        ImGui::InputText("論理パス", m_Path, sizeof(m_Path));
        const auto select = [this](Asset& asset)
        {
            m_Selected = &asset;
            m_LoadError = nullptr;
            m_EditError = nullptr;
            m_bRevisionPending = false;
            m_SaveResult.clear();
        };

        if (ImGui::Button("読み込む"))
        {
            const auto path = NorvesLib::Core::Asset::AssetPath::Normalize(m_Path);
            const auto& key = path.GetLogicalPath();
            constexpr char suffix[] = ".furmat.json";
            if (!path.HasLogicalPath() || key.size() < sizeof(suffix) - 1 ||
                std::strcmp(key.c_str() + key.size() - (sizeof(suffix) - 1), suffix) != 0)
            {
                m_LoadError = "読み込み失敗。末尾が .furmat.json の論理パスを指定してください。";
            }
            else
            {
                TSharedPtr<const NorvesLib::Core::Asset::AssetSystem> assets;
                if (m_Data.m_GetAssetSystem.IsBound())
                {
                    assets = m_Data.m_GetAssetSystem.Invoke();
                }
#if NORVES_BUILD_DEVELOPMENT
                // 目録を使わない起動では、既定の資産フォルダーから元の JSON を読む。
                if (!assets)
                {
                    assets = MakeShared<NorvesLib::Core::Asset::AssetSystem>();
                }
#endif
                select(m_Assets[key]);
                m_Selected->Load(m_Resources, assets, key.c_str());
            }
        }
        if (m_LoadError)
        {
            ImGui::TextWrapped("%s", m_LoadError);
        }
        if (!m_Selected)
        {
            ImGui::TextUnformatted("材質は未選択です。");
            return;
        }

        if (ImGui::BeginCombo("選択中の材質", m_Selected->GetLogicalPath().c_str()))
        {
            for (auto& [key, asset] : m_Assets)
            {
                if (ImGui::Selectable(key.c_str(), m_Selected == &asset))
                {
                    select(asset);
                    std::snprintf(m_Path, sizeof(m_Path), "%s", key.c_str());
                }
            }
            ImGui::EndCombo();
        }
        switch (m_Selected->GetState())
        {
        case FurMaterialAssetState::Loading:
            ImGui::TextUnformatted("読み込み中");
            break;
        case FurMaterialAssetState::Failed:
            ImGui::TextWrapped("読み込み失敗。%s", m_Selected->GetError().c_str());
            break;
        case FurMaterialAssetState::Ready:
            ImGui::TextUnformatted("読み込み完了");
            break;
        case FurMaterialAssetState::Empty:
            break;
        }
    }

    void FurMaterialEditView::DrawSlot(Skin& skin, Material material)
    {
        const auto count = skin.GetMaterialSlotCount();
        if (!count)
        {
            ImGui::TextUnformatted("割り当てられるスロットがありません。");
            return;
        }
        if (m_Slot >= count)
        {
            m_Slot = 0;
        }
        const uint32_t first = 0;
        const uint32_t last = count - 1;
        if (ImGui::SliderScalar("スロット", ImGuiDataType_U32, &m_Slot, &first, &last, "%u", ImGuiSliderFlags_AlwaysClamp))
        {
            m_SlotError = nullptr;
        }

        auto& slots = m_Slots[m_SkinId];
        auto found = slots.find(m_Slot);
        if (found != slots.end() && !IsSlotOverriddenWith(skin, m_Slot, found->second.Assigned))
        {
            // メッシュの世代が変わったり、外部で個別設定が変更・解除されたりしたら、復元用の記録を破棄する。
            slots.erase(found);
            found = slots.end();
        }
        ImGui::BeginDisabled(!material.IsValid());
        if (ImGui::Button("割り当てる"))
        {
            Material original{};
            (void)skin.TryGetSlotMaterialOverride(m_Slot, original);
            if (skin.SetMaterial(m_Slot, material))
            {
                found = slots.try_emplace(m_Slot, SlotEdit{original, material}).first;
                found->second.Assigned = material;
                m_SlotError = nullptr;
            }
            else
            {
                m_SlotError = "このスロットに材質を割り当てられませんでした。";
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(found == slots.end());
        if (ImGui::Button("元に戻す"))
        {
            if (skin.SetMaterial(m_Slot, found->second.Original))
            {
                slots.erase(found);
                m_SlotError = nullptr;
            }
            else
            {
                m_SlotError = "このスロットの材質を元に戻せませんでした。";
            }
        }
        ImGui::EndDisabled();
        const auto assigned = skin.GetMaterial(m_Slot);
        for (const auto& [path, asset] : m_Assets)
        {
            if (assigned.IsValid() && assigned == asset.GetMaterial())
            {
                ImGui::TextWrapped("割り当て中　%s", path.c_str());
                break;
            }
        }
        if (m_SlotError)
        {
            ImGui::TextWrapped("%s", m_SlotError);
        }
    }

    void FurMaterialEditView::DrawSkin(Material material)
    {
        const auto skins = CollectSkins(m_World);
        if (skins.empty())
        {
            ImGui::TextUnformatted("シーンにスキンがありません。");
            return;
        }
        Skin* selected = nullptr;
        for (auto* skin : skins)
        {
            if (skin->GetComponentId() == m_SkinId)
            {
                selected = skin;
            }
        }
        if (ImGui::BeginCombo("スキン", selected ? SkinLabel(*selected).c_str() : "選択してください"))
        {
            for (auto* skin : skins)
            {
                if (ImGui::Selectable(SkinLabel(*skin).c_str(), selected == skin))
                {
                    selected = skin;
                    m_SkinId = skin->GetComponentId();
                    m_Slot = 0;
                    m_SlotError = nullptr;
                }
            }
            ImGui::EndCombo();
        }
        if (!selected)
        {
            return;
        }

        DrawSlot(*selected, material);
        if (auto* coat = FindActiveCoatForSkin(*selected))
        {
            const auto rememberWetness = [this, coat, selected]()
            {
                m_OriginalCoatWetness.try_emplace(coat->GetComponentId(),
                    CoatWetness{
                        .OwnerId = coat->GetOwnerId(),
                        .SkinId = selected->GetComponentId(),
                        .Wetness = coat->GetWetness(),
                        .SkinWetness = selected->GetFurWetness(),
                        .bFrozen = coat->IsWetnessFrozen()});
            };
            float wetness = coat->GetWetness();
            if (ImGui::SliderFloat("濡れ度（試験用）", &wetness, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            {
                rememberWetness();
                coat->SetWetness(wetness);
                coat->SetWetnessFrozen(true);
                // ポーズ中は TickFurCoat が動かないので、ここでスキンにも渡す。
                selected->SetFurWetness(coat->GetWetness());
            }
            if (ImGui::Button("時間で変える"))
            {
                rememberWetness();
                coat->SetWetnessFrozen(false);
            }
            return;
        }

        const float previous = selected->GetShadingParams(0);
        float wetness = std::clamp(previous, 0.0f, 1.0f);
        bool changed = ImGui::SliderFloat("濡れ度（試験用）", &wetness, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::Button("材質の値に戻す"))
        {
            wetness = -1.0f;
            changed = true;
        }
        if (changed)
        {
            m_OriginalWetness.try_emplace(m_SkinId, previous);
            selected->SetShadingParams(0, wetness);
        }
        if (selected->GetShadingParams(0) < 0.0f)
        {
            ImGui::SameLine();
            ImGui::TextUnformatted("材質の値を使用中");
        }
    }

    void FurMaterialEditView::DrawValues(Asset& asset)
    {
        // 毎回、反映済みの値から始める。不正な変更を次の操作や保存へ持ち越さない。
        const auto& desc = asset.GetDesc();
        FurMaterialData values;
        values.Params = desc.Params;
        values.RegionCount = desc.RegionCount;
        std::copy_n(desc.Regions, desc.RegionCount, values.Regions);

        Sliders edit;
        if (ImGui::CollapsingHeader("形と色", ImGuiTreeNodeFlags_DefaultOpen))
        {
            DrawShape(edit, values.Params);
        }
        if (ImGui::CollapsingHeader("濡れたときの変化"))
        {
            DrawWetResponse(edit, values.Params);
        }
        if (ImGui::CollapsingHeader("領域ごとの値"))
        {
            DrawRegions(edit, values);
        }
        if (ImGui::CollapsingHeader("距離ごとの殻の枚数"))
        {
            DrawLevels(edit, values.Params);
        }

        if (edit.bChanged)
        {
            const auto before = asset.GetRevision();
            if (asset.SetValues(values.Params, values.Regions, values.RegionCount))
            {
                m_EditError = nullptr;
                m_SaveResult.clear();
                if (!m_bRevisionPending && asset.GetRevision() > before)
                {
                    m_FirstRevision = before;
                    m_bRevisionPending = true;
                }
            }
            else if (!IsValidFurMaterialData(values))
            {
                m_EditError = "変更を反映できません。開始距離は 0 以上で段ごとに大きくし、"
                              "殻の枚数は上限と前の段の枚数を超えないようにしてください。";
            }
            else
            {
                m_EditError = "描画用の材質を更新できませんでした。直前の値を保ちます。";
            }
        }
        if (edit.bFinished && m_bRevisionPending)
        {
            NORVES_LOG_INFO("FurMaterialEdit", "ファー材質を更新しました。path=%s previousRevision=%llu revision=%llu",
                            asset.GetLogicalPath().c_str(), m_FirstRevision, asset.GetRevision());
            m_bRevisionPending = false;
        }
        if (m_EditError)
        {
            ImGui::TextWrapped("%s", m_EditError);
        }
    }

    void FurMaterialEditView::DrawSave(Asset& asset)
    {
        ImGui::Text("材質の更新番号 (Revision)  %llu", asset.GetRevision());
#if NORVES_BUILD_DEVELOPMENT
        if (ImGui::Button("保存"))
        {
            AnsiString path;
            AnsiString error;
            if (asset.SaveJson(path, error))
            {
                m_SaveResult = "保存しました。";
                m_SaveResult += path;
            }
            else
            {
                m_SaveResult = "保存失敗。";
                m_SaveResult += error;
            }
        }
        if (!m_SaveResult.empty())
        {
            ImGui::TextWrapped("%s", m_SaveResult.c_str());
            ImGui::TextWrapped("目録にある材質は、焼き直すまで保存前の値で読み込まれます。");
        }
#else
        ImGui::TextUnformatted("JSON に保存できるのは開発ビルドだけです。");
#endif
    }

    void FurMaterialEditView::OnImGui()
    {
        const float unit = ImGui::GetFontSize();
        ImGui::SetNextWindowSize(ImVec2(36.0f * unit, 29.0f * unit), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(25.0f * unit, 2.0f * unit), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("ファー材質の編集"))
        {
            ImGui::End();
            return;
        }

        if (m_Data.m_FurDebug)
        {
            if (auto* coat = m_Data.m_FurDebug->GetCylinderCoat())
            {
                DrawCylinderRain(*m_Data.m_FurDebug, *coat);
            }
        }
        DrawLoad();
        if (m_Selected)
        {
            ImGui::SeparatorText("割り当て");
            const auto material = m_Selected->GetMaterial();
            DrawSkin(material);
            if (material.IsValid())
            {
                ImGui::SeparatorText("材質の調整");
                ImGui::PushID(m_Selected);
                DrawValues(*m_Selected);
                DrawSave(*m_Selected);
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void FurMaterialEditView::RestoreAndReset()
    {
        if (m_Assets.empty())
        {
            return;
        }
        for (auto* skin : CollectSkins(m_World))
        {
            const uint64_t id = skin->GetComponentId();
            if (const auto edits = m_Slots.find(id); edits != m_Slots.end())
            {
                for (const auto& [slot, edit] : edits->second)
                {
                    if (IsSlotOverriddenWith(*skin, slot, edit.Assigned))
                    {
                        if (!skin->SetMaterial(slot, edit.Original))
                        {
                            NORVES_LOG_WARNING("FurMaterialEdit", "元の材質に戻せませんでした。skin=%llu slot=%u", id, slot);
                        }
                    }
                }
            }
            if (const auto wet = m_OriginalWetness.find(id); wet != m_OriginalWetness.end())
            {
                skin->SetShadingParams(0, wet->second);
            }
        }
        for (const auto& [id, original] : m_OriginalCoatWetness)
        {
            auto* owner = m_World.FindEntityByObjectId(original.OwnerId);
            auto* coat = owner ? owner->GetComponent<Component::FurCoatComponent>() : nullptr;
            if (coat && !coat->IsPendingDestroy() && coat->GetComponentId() == id)
            {
                coat->SetWetness(original.Wetness);
                coat->SetWetnessFrozen(original.bFrozen);
                if (auto* skin = owner->GetComponent<Skin>(); skin && FindActiveCoatForSkin(*skin) == coat)
                {
                    // 部品を有効に戻した直後は、次の Tick までスキンの濡れ度が未指定のことがある。
                    skin->SetFurWetness(skin->GetComponentId() == original.SkinId
                        ? original.SkinWetness : coat->GetWetness());
                }
            }
        }
        m_Slots.clear();
        m_OriginalWetness.clear();
        m_OriginalCoatWetness.clear();
        m_Selected = nullptr;
        for (auto& [key, asset] : m_Assets)
        {
            asset.Reset();
        }
        m_Assets.clear();
    }

    void FurMaterialEditSubRoutine::Enter(GameMode::GameModeContext&)
    {
        NorvesLib::Modules::Gui::RegisterImGuiView(&m_View);
    }

    void FurMaterialEditSubRoutine::Leave(GameMode::GameModeContext&)
    {
        NorvesLib::Modules::Gui::UnregisterImGuiView(&m_View);
        m_View.RestoreAndReset();
    }
}

#endif
