#if defined(NORVES_ENABLE_IMGUI)

#include "GameModes/AssetPreview/AssetPreviewView.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Debug/TuningRegistry.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Math/Quaternion.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "GameModes/AssetPreview/AssetPreviewInspection.h"
#include "GameModes/AssetPreview/AssetPreviewLoadProfile.h"
#include "GameModes/AssetPreview/AssetPreviewMode.h"
#include "GameModes/AssetPreview/AssetPreviewTextureBoard.h"

#include "imgui.h"

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Rendering = Core::Rendering;
    using Core::Container::String;
    using Core::Container::VariableArray;
    using Rendering::DebugViewMode;

    namespace
    {
        const AssetPreviewSkeletalResult* FindSkeletalResult(const AssetPreviewInstance& instance)
        {
            const auto* result = instance.Skeletal.get();
            return instance.bSkeletal && result && result->Asset ? result : nullptr;
        }

        String AssetLabel(const AssetPreviewInstance& instance)
        {
            return (instance.bSkeletal ? "【骨格】" : "【静的】") + instance.Path;
        }

        bool SelectItem(size_t index, const char* label, bool bSelected)
        {
            // パスやクリップ名が同じ項目も別々に選べるようにする。
            ImGui::PushID(static_cast<int>(index));
            const bool bClicked = ImGui::Selectable(label, bSelected);
            if (bSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
            ImGui::PopID();
            return bClicked;
        }

        void DrawTurntable(Core::World& world, AssetPreviewInstance& instance)
        {
            constexpr float limit = kAssetPreviewMaxTurntableDegreesPerSecond;
            ImGui::SliderFloat("回転速度", &instance.TurntableDegreesPerSecond, -limit, limit,
                               "%.1f 度/秒", ImGuiSliderFlags_AlwaysClamp);
            ImGui::Checkbox("回転を一時停止", &instance.bTurntablePaused);
            ImGui::SameLine();
            if (ImGui::Button("角度を 0 に戻す"))
            {
                instance.TurntableAngleDegrees = 0.0f;
                // 停止中は回転台の更新が親の回転を書き換えない。
                auto* parent = world.FindEntityByObjectId(instance.ParentId);
                if (parent && parent->IsActive() && !parent->IsPendingDestroy())
                {
                    parent->SetLocalRotation(NorvesLib::Math::Quaternion::Identity);
                }
            }
        }

        void DrawViewModes(Rendering::RenderWorld& world, bool& bChangedMode)
        {
            const auto current = world.GetMainViewportDebugViewMode();
            const auto choose = [&](const char* label, DebugViewMode mode)
            {
                if (ImGui::RadioButton(label, current == mode))
                {
                    world.SetDebugViewModeAll(mode);
                    bChangedMode = true;
                }
            };
            choose("通常", DebugViewMode::Normal);
            ImGui::SameLine();
            choose("ワイヤ", DebugViewMode::Wireframe);
            ImGui::TextUnformatted("G バッファ");
            choose("基本色", DebugViewMode::GBufferAlbedo);
            ImGui::SameLine();
            choose("法線", DebugViewMode::GBufferNormal);
            ImGui::SameLine();
            choose("材質", DebugViewMode::GBufferMaterial);
            ImGui::SameLine();
            choose("深度", DebugViewMode::GBufferDepth);
        }

        void DrawClips(Core::Component::SkinnedMeshComponent& component, const AssetPreviewSkeletalResult& result,
                       bool& bClipFailed)
        {
            // バインド姿勢でも、姿勢の計算用にクリップの資源が残る。
            auto clip = component.GetAnimationClip();
            const bool bBind = component.IsExternalAnimationDriven() || !clip;
            constexpr const char* bindLabel = "バインド姿勢";
            const auto& asset = *result.Asset;
            const auto isSelected = [&](size_t index)
            {
                return !bBind && asset.GetClip(index).get() == clip.get();
            };
            String label;
            const char* preview = bindLabel;
            if (!bBind)
            {
                // 一覧を閉じている間は、現在のクリップの表示名だけを作る。
                const auto& name = clip->GetClip().Name;
                preview = name.empty() ? "（名前なし）" : name.c_str();
                const size_t count = asset.GetClipCount();
                for (size_t i = 0; i < count; ++i)
                {
                    if (isSelected(i))
                    {
                        label = MakeAssetPreviewClipLabel(i, name);
                        preview = label.c_str();
                        break;
                    }
                }
            }
            if (ImGui::BeginCombo("クリップ名", preview))
            {
                if (ImGui::Selectable(bindLabel, bBind))
                {
                    ResetAssetPreviewBindPose(component, result);
                    bClipFailed = false;
                }
                const auto entries = CollectAssetPreviewClips(asset);
                for (size_t i = 0; i < entries.size(); ++i)
                {
                    const auto& entry = entries[i];
                    if (SelectItem(i, entry.Label.c_str(), isSelected(entry.Index)))
                    {
                        bClipFailed = !SelectAssetPreviewClip(component, asset, entry.Index,
                                                             component.IsPlaying(), 0.0f);
                    }
                }
                ImGui::EndCombo();
                clip = component.GetAnimationClip();
            }
            if (bClipFailed)
            {
                ImGui::TextUnformatted("クリップを切り替えられませんでした");
            }

            if (!clip || component.IsExternalAnimationDriven())
            {
                return;
            }
            bool bPlaying = component.IsPlaying();
            if (ImGui::Checkbox("再生", &bPlaying))
            {
                component.SetPlaying(bPlaying);
            }
            ImGui::SameLine();
            bool bLooping = component.IsLooping();
            if (ImGui::Checkbox("ループ", &bLooping))
            {
                component.SetLooping(bLooping);
            }
            float rate = component.GetPlaybackRate();
            if (ImGui::SliderFloat("再生速度", &rate, 0.0f, 4.0f, "%.2f 倍", ImGuiSliderFlags_AlwaysClamp))
            {
                component.SetPlaybackRate(rate);
            }
            float time = component.GetAnimationTimeSeconds();
            if (ImGui::SliderFloat("時刻", &time, 0.0f, clip->GetClip().DurationSeconds, "%.3f 秒",
                                   ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat))
            {
                component.SetAnimationTimeSeconds(time);
            }
        }

        void DrawCount(const char* label, AssetViewerCount count)
        {
            if (count.bKnown)
            {
                ImGui::Text("%s  %llu", label, count.Value);
            }
            else
            {
                ImGui::Text("%s  不明", label);
            }
        }

        const char* ReloadReasonLabel(const String& reason)
        {
            // 処理名や終了コードが続く場合は先頭の理由コードで説明を選ぶ。
            const Core::Container::StringView detail(reason.c_str(), reason.size());
            const auto code = detail.substr(0, detail.find(':'));
            static constexpr struct
            {
                const char* Code;
                const char* Label;
            } reasons[] = {
                {"cooked_only", "クック済みのデータだけを読む設定です"},
                {"watcher_unavailable", "ファイルの変更を監視できません"},
                {"assetcook_missing", "AssetCook が見つかりません"},
                {"source_missing", "元のファイルが見つかりません"},
                {"source_not_gltf", "元のファイルが glTF / GLB 形式ではありません"},
                {"session_directory_failed", "再読み込み用のフォルダーを作れませんでした"},
                {"attempt_directory_failed", "焼き直し先のフォルダーを作れませんでした"},
                {"cook_spawn_failed", "AssetCook を起動できませんでした"},
                {"cook_poll_failed", "AssetCook の実行状態を確認できませんでした"},
                {"cook_timeout", "AssetCook の実行が制限時間を超えました"},
                {"cook_exit", "AssetCook がエラーで終了しました"},
                {"manifest_merge_failed", "焼き直した結果のマニフェストをまとめられませんでした"},
                {"bvh_settings_invalid", "BVH の設定（.preview.json）が正しくありません"},
                {"clips_missing", "前の版にあったクリップが新しい版にありません"},
                {"load_failed", "焼き直した資産を読み込めませんでした"},
                {"swap_failed", "新しい版に差し替えられませんでした"},
            };
            for (const auto& entry : reasons)
            {
                if (code.compare(entry.Code) == 0)
                {
                    return entry.Label;
                }
            }
            return "原因不明";
        }

        void DrawReloadStatus(const AssetPreviewReloadStatus& status)
        {
            ImGui::Text("版  %u", status.DisplayedVersion);
            if (!status.bEnabled)
            {
                ImGui::TextWrapped("再読み込み  無効（%s）", ReloadReasonLabel(status.DisabledReason));
            }
            else
            {
                switch (status.Phase)
                {
                case AssetViewerReloadPhase::Idle:
                    ImGui::TextUnformatted("再読み込み  待機中");
                    break;
                case AssetViewerReloadPhase::Cooking:
                    ImGui::TextUnformatted("再読み込み  焼いている");
                    break;
                case AssetViewerReloadPhase::Loading:
                    ImGui::TextUnformatted("再読み込み  読み込み中");
                    break;
                }
            }
            ImGui::Text("試行回数  %u", status.AttemptCount);
            if (status.LastCookMilliseconds >= 0.0)
            {
                ImGui::Text("最後の焼き直し  %.3f ms", status.LastCookMilliseconds);
            }
            if (!status.LastWarning.empty())
            {
                ImGui::TextWrapped("警告  %s（%s）", ReloadReasonLabel(status.LastWarning), status.LastWarning.c_str());
                for (const auto& name : status.MissingClips)
                {
                    ImGui::TextWrapped("・%s", name.c_str());
                }
            }
            if (!status.LastFailureReason.empty())
            {
                ImGui::TextWrapped("最後の失敗  %s（%s）", ReloadReasonLabel(status.LastFailureReason),
                                   status.LastFailureReason.c_str());
                ImGui::TextUnformatted("前の版を表示しています");
                if (!status.LastOutputTail.empty())
                {
                    ImGui::TextUnformatted("AssetCook の出力の末尾");
                    for (const auto& line : status.LastOutputTail)
                    {
                        ImGui::TextWrapped("%s", line.c_str());
                    }
                }
            }
        }

        void DrawLoadMilliseconds(double milliseconds)
        {
            if (milliseconds < 0.0)
            {
                ImGui::TextUnformatted("読み込み  記録なし");
            }
            else
            {
                ImGui::Text("読み込み  %.3f ms", milliseconds);
            }
        }

        double Megabytes(uint64_t bytes)
        {
            return static_cast<double>(bytes) / (1024.0 * 1024.0);
        }

        void DrawSummary(const AssetViewerAssetSummary& summary, const AssetViewerTotals& totals)
        {
            ImGui::SeparatorText("選んだ資産");
            DrawLoadMilliseconds(summary.LoadMilliseconds);
            DrawCount("三角形", summary.Triangles);
            DrawCount("頂点", summary.Vertices);
            DrawCount("サブメッシュ", summary.Submeshes);
            DrawCount("材質スロット", summary.MaterialSlots);
            DrawCount("関節", summary.Joints);
            DrawCount("1頂点に影響する関節の最大数", summary.MaxInfluences);
            if (summary.ClipNames.empty())
            {
                ImGui::TextUnformatted("クリップなし");
            }
            for (const auto& name : summary.ClipNames)
            {
                ImGui::TextWrapped("クリップ  %s", name.c_str());
            }
            for (const auto& texture : summary.Textures)
            {
                ImGui::TextWrapped("%s  %u×%u  ミップ数 %u  形式 %s  推定 %.3f MB", texture.Label.c_str(),
                                   texture.Width, texture.Height, texture.MipLevels, texture.FormatName.c_str(),
                                   Megabytes(texture.EstimatedBytes));
            }
            ImGui::Text("テクスチャの推定 VRAM  %.3f MB", Megabytes(summary.TextureBytes));
            ImGui::SeparatorText("全体");
            ImGui::Text("資産数  %llu", totals.AssetCount);
            ImGui::Text("三角形  %llu  頂点  %llu%s", totals.Triangles, totals.Vertices,
                        totals.bHasUnknown ? "（不明を除く）" : "");
            ImGui::Text("テクスチャの推定 VRAM  %.3f MB", Megabytes(totals.TextureBytes));
        }

        void DrawTuningItem(const NorvesLib::Debug::TuningItem& item)
        {
            using NorvesLib::Debug::TuningType;
            const char* label = (item.Label.empty() ? item.Name : item.Label).c_str();
            const char* unit = item.Unit.c_str();
            switch (item.Type)
            {
            case TuningType::Float:
                ImGui::Text("%s  %.6g %s", label, *item.Float.Value, unit);
                break;
            case TuningType::Int:
                ImGui::Text("%s  %d %s", label, *item.Int.Value, unit);
                break;
            case TuningType::Bool:
                ImGui::Text("%s  %s %s", label, *item.Bool.Value ? "有効" : "無効", unit);
                break;
            case TuningType::Vector3:
            case TuningType::Color:
            {
                const auto& value = *item.Vector.Value;
                ImGui::Text("%s  (%.6g, %.6g, %.6g) %s", label, value.x, value.y, value.z, unit);
                break;
            }
            }
        }

        void DrawTuning(const NorvesLib::Debug::TuningRegistry& registry)
        {
            bool bFound = false;
            for (size_t i = 0; i < registry.GetGroupCount(); ++i)
            {
                const auto& group = *registry.GetGroup(i);
                if (!IsAssetViewerTuningGroup(group.GetName()))
                {
                    continue;
                }
                bFound = true;
                ImGui::SeparatorText((group.GetLabel().empty() ? group.GetName() : group.GetLabel()).c_str());
                for (size_t j = 0; j < group.GetItemCount(); ++j)
                {
                    DrawTuningItem(group.GetItem(j));
                }
            }
            ImGui::TextUnformatted(bFound ? "値を変更するには「調整値」窓を開いてください。"
                                          : "ファーと濡れの調整値は登録されていません");
        }
    } // 無名名前空間

    AssetPreviewView::~AssetPreviewView()
    {
        Detach();
    }

    void AssetPreviewView::Attach(Core::GameMode::GameModeContext& ctx, AssetPreviewData& data,
                                  AssetPreviewTextureBoard* pBoard, const AssetPreviewLoadProfileTap* pLoadProfile)
    {
        Detach();
        m_pWorld = &ctx.WorldRef;
        m_pRenderWorld = &ctx.EngineRef.GetRenderWorld();
        m_pRenderResources = &ctx.RenderResourcesRef;
        m_pRegistry = &ctx.EngineRef.GetTuningRegistry();
        m_pData = &data;
        m_pBoard = pBoard;
        m_pLoadProfile = pLoadProfile;
        m_EntryMode = m_pRenderWorld->GetMainViewportDebugViewMode();
        NorvesLib::Modules::Gui::RegisterImGuiView(this);
    }

    void AssetPreviewView::Detach()
    {
        if (!m_pData)
        {
            return;
        }
        NorvesLib::Modules::Gui::UnregisterImGuiView(this);
        if (m_bChangedMode)
        {
            m_pRenderWorld->SetDebugViewModeAll(m_EntryMode);
            m_bChangedMode = false;
        }
        SelectAsset(0);
        m_Summaries.clear();
        m_Violations.clear();
        m_Totals = {};
        m_SwapCount = 0;
        m_pWorld = nullptr;
        m_pRenderWorld = nullptr;
        m_pRenderResources = nullptr;
        m_pRegistry = nullptr;
        m_pData = nullptr;
        m_pBoard = nullptr;
        m_pLoadProfile = nullptr;
    }

    void AssetPreviewView::SelectAsset(size_t index)
    {
        if (m_pBoard)
        {
            m_pBoard->Hide();
        }
        m_AssetIndex = index;
        m_TextureIndex = 0;
        m_Channel = AssetViewerChannel::Color;
        m_bClipFailed = false;
    }

    void AssetPreviewView::RefreshAfterSwap()
    {
        if (!m_pData || m_SwapCount == m_pData->m_Reloader.GetSwapCount())
        {
            return;
        }
        const auto& reloader = m_pData->m_Reloader;
        m_SwapCount = reloader.GetSwapCount();
        size_t index = 0;
        if (reloader.TryGetLastSwappedIndex(index) && index == m_AssetIndex)
        {
            // 選択中の資産だけ、旧版の画像とクリップの操作結果を破棄する。
            SelectAsset(index);
        }
        RebuildSummaries();
    }

    void AssetPreviewView::RebuildSummaries()
    {
        m_Summaries.clear();
        m_Violations.clear();
        const auto& instances = m_pData->m_Instances;
        m_Summaries.reserve(instances.size());
        const auto limits = GetAssetViewerDefaultLimits();
        VariableArray<AssetViewerLimitViolation> violations;
        for (size_t i = 0; i < instances.size(); ++i)
        {
            const auto& instance = instances[i];
            AssetViewerAssetInput input;
            if (!instance.bSkeletal)
            {
                InspectAssetPreviewStaticModel(m_pRenderResources->MegaGeometry(), instance.MegaMesh,
                                               *m_pRenderResources, input);
            }
            else if (const auto* result = FindSkeletalResult(instance))
            {
                InspectAssetPreviewSkeletal(*result->Asset, instance.ResolveSkinnedMesh(*m_pWorld),
                                            *m_pRenderResources, input);
            }

            input.LoadMilliseconds = instance.LoadMilliseconds;
            // 取得できない項目も「不明」として残し、配置の一覧と添字をそろえる。
            auto& summary = m_Summaries.emplace_back(SummarizeAssetViewerAsset(input));
            for (size_t j = 0; j < summary.Textures.size(); ++j)
            {
                // 別の材質に同じ用途の画像がある場合も一覧と選択欄を照合できるようにする。
                auto& texture = summary.Textures[j];
                Core::Container::StringBuilder label;
                label.AppendFormat("%zu. %s", j + 1, texture.Label.c_str());
                texture.Label = label.ToString();
            }
            CollectAssetViewerLimitViolations(summary, limits, violations);
            for (const auto& violation : violations)
            {
                m_Violations.push_back({i, violation});
            }
        }
        m_Totals = SumAssetViewerTotals(m_Summaries);
    }

    void AssetPreviewView::DrawTextureControls(const AssetViewerAssetSummary& summary)
    {
        if (!m_pBoard || !m_pBoard->IsAvailable())
        {
            ImGui::TextWrapped("画面用の板を作れないので表示できません（Canvas がありません）");
            return;
        }
        const auto& textures = summary.Textures;
        if (textures.empty())
        {
            ImGui::TextUnformatted("表示できるテクスチャがありません");
            return;
        }

        bool bShow = false;
        if (ImGui::BeginCombo("テクスチャ", textures[m_TextureIndex].Label.c_str()))
        {
            for (size_t i = 0; i < textures.size(); ++i)
            {
                if (SelectItem(i, textures[i].Label.c_str(), i == m_TextureIndex))
                {
                    m_TextureIndex = i;
                    bShow = true;
                }
            }
            ImGui::EndCombo();
        }
        constexpr AssetViewerChannel channels[] = {AssetViewerChannel::Color, AssetViewerChannel::Red,
                                                   AssetViewerChannel::Green, AssetViewerChannel::Blue,
                                                   AssetViewerChannel::Alpha};
        for (auto channel : channels)
        {
            if (channel != AssetViewerChannel::Color)
            {
                ImGui::SameLine();
            }
            if (ImGui::RadioButton(GetAssetViewerChannelLabel(channel), channel == m_Channel))
            {
                m_Channel = channel;
                bShow = true;
            }
        }
        if (ImGui::Button("表示") || bShow)
        {
            m_pBoard->Show(Rendering::TextureHandle{textures[m_TextureIndex].Key}, m_Channel);
        }
        ImGui::SameLine();
        if (ImGui::Button("隠す"))
        {
            m_pBoard->Hide();
        }
    }

    void AssetPreviewView::DrawViolations() const
    {
        if (m_Violations.empty() && m_pData->m_LimitRejections.empty())
        {
            ImGui::TextUnformatted("違反なし");
            return;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
        for (const auto& violation : m_Violations)
        {
            const auto& path = m_pData->m_Instances[violation.AssetIndex].Path;
            const auto& detail = violation.Detail;
            ImGui::TextWrapped("%s: %s %llu / %llu", path.c_str(), GetAssetViewerLimitLabel(detail.Kind),
                               detail.Value, detail.Limit);
        }
        for (const auto& rejection : m_pData->m_LimitRejections)
        {
            ImGui::TextWrapped("%s: %s が上限 %llu を超えるため読み込みで拒否", rejection.Path.c_str(),
                               GetAssetViewerLimitLabel(rejection.Kind), rejection.Limit);
        }
        ImGui::PopStyleColor();
    }

    void AssetPreviewView::DrawMissingItems() const
    {
        if (m_pData->m_MissingItems.empty())
        {
            ImGui::TextUnformatted("なし");
        }
        for (const auto& item : m_pData->m_MissingItems)
        {
            ImGui::TextWrapped("%s: %s", item.Path.c_str(), item.Reason.c_str());
        }
    }

    void AssetPreviewView::DrawPlacedAssets()
    {
        auto& instances = m_pData->m_Instances;
        if (m_Summaries.size() != instances.size())
        {
            SelectAsset(0);
            RebuildSummaries();
        }
        if (instances.empty())
        {
            ImGui::TextUnformatted("表示できる資産がありません");
            return;
        }
        if (ImGui::BeginCombo("資産", instances[m_AssetIndex].Path.c_str()))
        {
            for (size_t i = 0; i < instances.size(); ++i)
            {
                if (SelectItem(i, AssetLabel(instances[i]).c_str(), i == m_AssetIndex) && i != m_AssetIndex)
                {
                    SelectAsset(i);
                }
            }
            ImGui::EndCombo();
        }
        auto& instance = instances[m_AssetIndex];
        const auto& summary = m_Summaries[m_AssetIndex];
        ImGui::TextWrapped("%s  %s", instance.bSkeletal ? "骨格" : "静的", instance.Path.c_str());
        const auto statuses = m_pData->m_Reloader.GetStatuses();
        if (m_AssetIndex < statuses.size())
        {
            DrawReloadStatus(statuses[m_AssetIndex]);
        }
        DrawLoadMilliseconds(instance.LoadMilliseconds);
        if (!instance.bSkeletal)
        {
            // 配置後にログが届く場合があるので、最終処理の時間は毎回問い合わせる。
            double ms = 0.0;
            if (m_pLoadProfile && m_pLoadProfile->TryGetFinalizeMilliseconds(instance.RequestId, ms))
            {
                ImGui::Text("読み込みの最終処理  %.3f ms", ms);
            }
            else
            {
                ImGui::TextUnformatted("読み込みの最終処理  記録なし");
            }
        }

        if (ImGui::CollapsingHeader("回転台", ImGuiTreeNodeFlags_DefaultOpen))
        {
            DrawTurntable(*m_pWorld, instance);
        }
        if (ImGui::CollapsingHeader("表示モード", ImGuiTreeNodeFlags_DefaultOpen))
        {
            DrawViewModes(*m_pRenderWorld, m_bChangedMode);
        }
        ImGui::Checkbox("全資産の骨格の線を表示", &m_pData->m_bSkeletonLines);
        if (instance.bSkeletal)
        {
            ImGui::Text("選んだ資産の骨格の線  %zu 本", instance.BonePairs.size());
            const auto* result = FindSkeletalResult(instance);
            auto* component = instance.ResolveSkinnedMesh(*m_pWorld);
            if (result && component && ImGui::CollapsingHeader("クリップ", ImGuiTreeNodeFlags_DefaultOpen))
            {
                DrawClips(*component, *result, m_bClipFailed);
            }
        }
        if (ImGui::CollapsingHeader("テクスチャのチャンネル"))
        {
            DrawTextureControls(summary);
        }
        if (ImGui::CollapsingHeader("資産の数"))
        {
            DrawSummary(summary, m_Totals);
        }
        if (ImGui::CollapsingHeader("ファーと濡れの調整値"))
        {
            DrawTuning(*m_pRegistry);
        }
    }

    void AssetPreviewView::OnImGui()
    {
        if (!m_pData)
        {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2(540.0f, 640.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("資産プレビュー"))
        {
            if (!m_pData->m_bPlaced)
            {
                ImGui::TextUnformatted("読み込み中");
            }
            else
            {
                DrawPlacedAssets();
                if (ImGui::CollapsingHeader("制約の違反", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    DrawViolations();
                }
                if (!m_pData->m_Reloader.IsEnabled())
                {
                    ImGui::TextWrapped("再読み込みは無効です（%s）",
                                       ReloadReasonLabel(m_pData->m_Reloader.GetDisabledReason()));
                }
                if (ImGui::CollapsingHeader("読み込めなかったもの"))
                {
                    DrawMissingItems();
                }
            }
        }
        ImGui::End();
    }
} // 名前空間 Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI
