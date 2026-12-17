// 確認ビューアの資産と GPU 資源を記録するログの項目と出力関数を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/String.h"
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
