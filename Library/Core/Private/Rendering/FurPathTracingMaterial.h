// 連番のパストレーサーで体の表面に使う毛の平均色と粗さ。
#pragma once

namespace NorvesLib::Core::Rendering
{
    struct MaterialResourceData;
    struct RayTracingHitMaterialSnapshot;

    namespace MegaGeometry
    {
        struct MegaMeshMaterial;
    }

    /** @brief 毛の粗さを指定しなかったときの暫定値。 */
    inline constexpr float FurPathTracingDefaultRoughness = 0.8f;

    /**
     * @brief Fur の材質の写しに、根元から毛先までの平均色と粗さを設定する。
     *
     * MaterialCreateData::Roughness に 0 以上の値を指定すると粗さを、
     * MaterialCreateData::BaseColor の RGB に白以外を指定すると平均色を差し替えられる。
     * 毛の殻をラスタで描くときはどちらも使わない。
     */
    void ApplyFurPathTracingMaterial(const MaterialResourceData* materialData,
                                     RayTracingHitMaterialSnapshot& inOutMaterial);

    /** @brief MegaGeometry の Fur 材質には毛の設定がないため、既定の毛と領域を使う。 */
    void ApplyFurPathTracingMaterial(const MegaGeometry::MegaMeshMaterial& material,
                                     RayTracingHitMaterialSnapshot& inOutMaterial);
} // namespace NorvesLib::Core::Rendering
