// 確認ビューアの資産と GPU 資源を記録するログの項目と出力関数を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Core/Public/Rendering/RenderResourcesFwd.h"

#include <cstdint>

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
} // namespace NorvesLib::Core::Component

namespace Game::GameModes
{
    struct AssetPreviewSkeletalResult;

    /// 集計用の台本が読み取る行の識別子、項目名、制約の種類。
    namespace AssetPreviewReportKeys
    {
        inline constexpr char Asset[] = "ASSET_VIEWER_ASSET";
        inline constexpr char Resources[] = "ASSET_VIEWER_RESOURCES";

        inline constexpr char WatchReady[] = "ASSET_VIEWER_WATCH_READY";
        inline constexpr char Reload[] = "ASSET_VIEWER_RELOAD";
        inline constexpr char ReloadWarning[] = "ASSET_VIEWER_RELOAD_WARNING";
        inline constexpr char ReloadFailed[] = "ASSET_VIEWER_RELOAD_FAILED";
        inline constexpr char ReloadOutput[] = "ASSET_VIEWER_RELOAD_OUTPUT";
        inline constexpr char ReloadStart[] = "ASSET_VIEWER_RELOAD_START";
        inline constexpr char ReloadDisabled[] = "ASSET_VIEWER_RELOAD_DISABLED";
        inline constexpr char ReloadCancelled[] = "ASSET_VIEWER_RELOAD_CANCELLED";

        inline constexpr char CookMilliseconds[] = "cook_ms";
        inline constexpr char Reason[] = "reason";
        inline constexpr char Source[] = "source";
        inline constexpr char Attempt[] = "attempt";
        inline constexpr char Line[] = "line";
        inline constexpr char Tried[] = "tried";

        inline constexpr char Path[] = "path";
        inline constexpr char Kind[] = "kind";
        inline constexpr char Version[] = "version";
        inline constexpr char Triangles[] = "triangles";
        inline constexpr char Vertices[] = "vertices";
        inline constexpr char Joints[] = "joints";
        inline constexpr char Clips[] = "clips";
        inline constexpr char LoadMilliseconds[] = "load_ms";
        inline constexpr char Violations[] = "violations";
        inline constexpr char Influences[] = "influences";
        inline constexpr char MaterialSlots[] = "material_slots";
        inline constexpr char Submeshes[] = "submeshes";

        inline constexpr char Trigger[] = "trigger";
        inline constexpr char Textures[] = "textures";
        inline constexpr char Buffers[] = "buffers";
        inline constexpr char TextureBytes[] = "texture_bytes";
        inline constexpr char BufferBytes[] = "buffer_bytes";
        inline constexpr char Materials[] = "materials";
        inline constexpr char Meshes[] = "meshes";
        inline constexpr char Models[] = "models";
    } // namespace AssetPreviewReportKeys

    /// 空白区切りのログで値を 1 項目として読めるよう、区切り文字と制御文字を符号化して追記する。
    void AppendAssetPreviewReportValue(NorvesLib::Core::Container::StringBuilder& line,
                                       NorvesLib::Core::Container::StringView value);

    /// 表示中の資産 1 件の情報。骨格とメッシュへのポインタは出力中だけ借りる。
    struct AssetPreviewReportInput
    {
        NorvesLib::Core::Container::String Path;
        uint32_t Version = 0;
        bool bSkeletal = false;
        NorvesLib::Core::Rendering::MegaGeometry::MegaMeshHandle MegaMesh;
        const AssetPreviewSkeletalResult* pSkeletal = nullptr;
        NorvesLib::Core::Component::SkinnedMeshComponent* pSkinnedMesh = nullptr;
        double LoadMilliseconds = -1.0; // 負なら記録なし。
    };

    /// 資産の数量、クリップ名、読み込み時間、制約違反を 1 行に記録する。
    void LogAssetPreviewAssetReport(NorvesLib::Core::Rendering::RenderResources& resources,
                                    const AssetPreviewReportInput& input);

    /// 初回表示（initial）または差し替え（reload）時の GPU 資源の数とバイト数を 1 行に記録する。
    void LogAssetViewerResources(NorvesLib::Core::Rendering::RenderResources& resources, const char* trigger,
                                 const NorvesLib::Core::Container::String& path, uint32_t version);
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
