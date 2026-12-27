#pragma once

#include "Resource/CollisionImportSettings.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonValue;
}
namespace NorvesLib::Core::AssetImport
{
    enum class SignedAxis : uint8_t { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };
    enum class FitAxis : uint8_t { None, Up, Forward, Longest };
    enum class OriginMode : uint8_t { Keep, BoundsCenter, BoundsBottomCenter, SurfaceCentroid, Custom };
    enum class WindingMode : uint8_t { Keep, Flip, Auto };
    enum class NormalRepairMode : uint8_t { Off, Invalid };

    struct MeshRepairImportSettings
    {
        bool bRequested = false; // repair にキーがあるときだけ修復を指定する。
        bool bWeld = true;
        bool bRemoveDegenerate = true;
        NormalRepairMode RecomputeNormals = NormalRepairMode::Invalid;
        bool bDropSmallComponents = false;
        uint32_t MaxComponentTriangles = 0; // 成分を除去するときだけ 1 以上。
        double MaxComponentAreaRatio = 0.0; // 成分を除去するときだけ 0 より大きく 1 未満。
    };

    struct MeshLodImportSettings
    {
        bool bRequested = false; // lod にキーがあるときだけ簡略化を指定する。
        uint32_t TargetTriangles = 0; // 0 は指定なし。
        double TargetRatio = 0.0; // 0 は指定なし。
        double MaxError = 0.01; // 境界ボックスの対角の長さに対する比。
        double NormalWeight = 0.2;
        double UvWeight = 0.1;
        bool bLockBoundary = true;
        bool bPermissive = false;

        bool operator==(const MeshLodImportSettings&) const = default;
    };

    struct ImportSettings
    {
        double Scale = 1.0;
        FitAxis Fit = FitAxis::None;
        double FitMeters = 1.0;
        SignedAxis Up = SignedAxis::PositiveY;
        SignedAxis Forward = SignedAxis::PositiveZ;
        bool bMirrorX = false;
        OriginMode Origin = OriginMode::Keep;
        double OriginOffset[3] = {};
        WindingMode Winding = WindingMode::Keep;
        bool bFlipU = false;
        bool bFlipV = false;
        MeshRepairImportSettings Repair;
        MeshLodImportSettings Lod;
        CollisionImportSettings Collision;
    };

    enum class SettingsResult : uint8_t
    {
        Success, InvalidRoot, InvalidVersion, UnknownField, DuplicateField,
        InvalidType, InvalidValue, UnsupportedFeature
    };
    [[nodiscard]] SettingsResult ValidateSettings(const ImportSettings& settings) noexcept;
    // 未知のキーと重複を拒否し、成功時だけ出力を置き換える。
    // meta は検証だけ行い、保存せずハッシュにも含めない。
    [[nodiscard]] SettingsResult ParseSettings(const JsonValue& root, ImportSettings& outSettings);

    inline constexpr uint32_t ImportSettingsSchemaVersion = 1;
    inline constexpr uint32_t ImportSettingsRepairVersion = 1;
    inline constexpr uint32_t ImportSettingsLodVersion = 1;
    inline constexpr size_t MaximumCanonicalSettingsSize = 52 + 20 + 42;
    struct CanonicalSettings
    {
        uint8_t Bytes[MaximumCanonicalSettingsSize] = {};
        size_t Size = 0;
    };
    // 基本の 52 バイトに、指定のある節だけを修復（20 バイト）、簡略化（42 バイト）の順に足す。
    // 衝突設定は含めず、EncodeCanonicalCollisionSettings で別に扱う。
    // リトルエンディアンで浮動小数は IEEE binary64。-0 を +0 に揃え、構造体のパディングは含めない。
    // 設定が不正なら Size は 0。呼び出し側は設定ファイルがあるときだけハッシュに連結する。
    [[nodiscard]] CanonicalSettings EncodeCanonicalSettings(const ImportSettings& settings) noexcept;
} // namespace NorvesLib::Core::AssetImport
