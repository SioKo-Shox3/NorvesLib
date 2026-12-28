#pragma once

#include "Rendering/RenderResourcesFwd.h"

namespace NorvesLib::Core::Rendering
{
    enum class MaterialTextureLoadMode
    {
        UseCurrentSetting,
        VirtualTexture,
        FullyResident
    };

    struct ModelLoadResourceContext
    {
        TextureResources &Textures;
        MegaGeometryResources &MegaGeometry;
        MaterialTextureLoadMode MaterialTextureMode = MaterialTextureLoadMode::UseCurrentSetting;
    };

    struct RenderResourceFrameContext
    {
        GpuResources *Gpu = nullptr;
        TextureResources *Textures = nullptr;
        MaterialResources *Materials = nullptr;
        MeshResources *Meshes = nullptr;
        MegaGeometryResources *MegaGeometry = nullptr;
    };

} // namespace NorvesLib::Core::Rendering
