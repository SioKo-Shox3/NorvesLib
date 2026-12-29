#pragma once

#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetProvenance.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Debug/DebugConfig.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonDocument;
}

namespace NorvesLib::Core::Asset
{
    enum class AssetKind : uint8_t
    {
        Unknown = 0,
        Texture = 1,
        Model = 2,
        Raw = 3,
        Audio = 4,
        Skeleton = 5,
        Animation = 6,
        World = 7,
        Material = 8,
        Collision = 9,
        Video = 10,
        // 11 と 12 は別の資産種別に使うために空けておく。
        Environment = 13
    };

    enum class AssetManifestParseStatus : uint8_t
    {
        Success,
        ParseError,
        RootNotObject,
        UnsupportedVersion,
        AssetsNotArray,
        RequiredFieldMissing,
        InvalidField,
        DuplicateAsset,
        InvalidProvenance
    };

    enum class AssetManifestResolveStatus : uint8_t
    {
        CookedReferenceFound,
        LooseFallbackManifestMissing,
        LooseFallbackVariantMissing,
        InvalidRequest,
        InvalidManifest
    };

    enum class AssetFallbackMode : uint8_t
    {
        FailOnCookedFailure,     ///< 登録がなければ元のファイルを読み、登録済みのデータを読めなければ失敗する。
        DebugAllowLooseFallback, ///< 登録済みのデータを読めない場合も元のファイルで代用する。
        CookedOnly               ///< クック済みのデータだけを読み、登録がない場合も失敗する。
    };

    struct AssetFallbackPolicy
    {
        AssetFallbackMode Mode = AssetFallbackMode::FailOnCookedFailure;
        bool bOverrideRequests = false; ///< 対象の種別では、要求ごとの指定より Mode を優先する。ただし明示した CookedOnly は維持する。
    };

    [[nodiscard]] constexpr AssetFallbackPolicy GetDefaultAssetFallbackPolicy() noexcept
    {
#if defined(NORVES_BUILD_DISTRIBUTION) && NORVES_BUILD_DISTRIBUTION
        return {AssetFallbackMode::CookedOnly, true};
#else
        return {};
#endif
    }

    [[nodiscard]] constexpr bool IsAssetFallbackPolicyTarget(AssetKind kind) noexcept
    {
        return kind == AssetKind::Texture || kind == AssetKind::Model || kind == AssetKind::Audio;
    }

    [[nodiscard]] constexpr AssetFallbackMode SelectAssetFallbackMode(const AssetFallbackPolicy &policy,
                                                                     AssetKind kind,
                                                                     AssetFallbackMode requested) noexcept
    {
        if (!IsAssetFallbackPolicyTarget(kind))
        {
            return requested == AssetFallbackMode::CookedOnly ? AssetFallbackMode::FailOnCookedFailure : requested;
        }
        if (requested == AssetFallbackMode::CookedOnly)
        {
            return requested;
        }
        return policy.bOverrideRequests ? policy.Mode : requested;
    }

    [[nodiscard]] constexpr bool IsCookedOnly(const AssetFallbackPolicy &policy, AssetKind kind) noexcept
    {
        return SelectAssetFallbackMode(policy, kind, AssetFallbackMode::FailOnCookedFailure) == AssetFallbackMode::CookedOnly;
    }

    enum class AssetCookedFailureKind : uint8_t
    {
        Unknown,
        PackageMissing,
        PackageReadFailed,
        PackageParseFailed,
        EntryMissing,
        EntryHashMismatch
    };

    enum class AssetFallbackAction : uint8_t
    {
        UseCooked,
        UseLoose,
        Fail
    };

    struct AssetSkeletalMetadata
    {
        uint32_t VertexCount = 0;
        uint32_t IndexCount = 0;
        uint32_t JointCount = 0;
        uint32_t ClipCount = 0;
        // 旧manifestの省略は未知。数量が判明している場合だけtrue。
        bool bHasSubmeshCounts = false;
        uint32_t SubmeshCount = 0;
        uint32_t MaterialSlotCount = 0;
    };

    // 分離v1はformat別の必須数量を持つ。旧Model metadataとは混用しない。
    struct AssetRigSplitMetadata
    {
        uint32_t Role = 0, Profile = 0;
        uint64_t SkeletonId = 0;
        uint32_t JointCount = 0, VertexCount = 0, IndexCount = 0;
        uint32_t SubmeshCount = 0, MaterialSlotCount = 0, MaterialCount = 0;
        uint32_t ClipCount = 0, SnapshotCount = 0, ChannelCount = 0, SampleCount = 0;
    };

    struct AssetVideoMetadata
    {
        uint32_t FrameCount = 0;
        uint32_t FpsNumerator = 0;
        uint32_t FpsDenominator = 0;

        bool operator==(const AssetVideoMetadata &other) const = default;

        [[nodiscard]] double GetFramesPerSecond() const noexcept
        {
            if (FpsNumerator == 0 || FpsDenominator == 0)
            {
                return 0.0;
            }
            return static_cast<double>(FpsNumerator) / FpsDenominator;
        }

        [[nodiscard]] double GetDurationSeconds() const noexcept
        {
            if (FpsNumerator == 0 || FpsDenominator == 0)
            {
                return 0.0;
            }
            return static_cast<double>(FrameCount) * FpsDenominator / FpsNumerator;
        }
    };

    struct AssetEnvironmentMetadata
    {
        float LuminanceScaleNits = 0.0f;
        uint32_t IblVersion = 0;

        bool operator==(const AssetEnvironmentMetadata& other) const = default;
    };

    struct AssetCookedReference
    {
        Container::AnsiString LogicalPath;
        AssetKind Kind = AssetKind::Unknown;
        uint64_t SourceHash = 0;
        Container::AnsiString SourceHashHex;
        Container::AnsiString Variant;
        Container::AnsiString Format;
        Container::AnsiString CookedPackage;
        Container::AnsiString EntryName;
        AssetPackageFourCC EntryType = 0;
        Container::AnsiString EntryTypeText;
        uint64_t CookedHash = 0;
        Container::AnsiString CookedHashHex;
        uint32_t CookedVersion = 0;
        bool bHasSkeletalMetadata = false;
        AssetSkeletalMetadata SkeletalMetadata;
        bool bHasRigSplitMetadata = false;
        AssetRigSplitMetadata RigSplitMetadata;
        bool bHasVideoMetadata = false;
        AssetVideoMetadata VideoMetadata;
        bool bHasEnvironmentMetadata = false;
        AssetEnvironmentMetadata EnvironmentMetadata;
        // 欄がない場合は空文字列。JSON の null は文字列 "null" として保持する。
        Container::AnsiString PreservedMetadataJson;
        bool bHasProvenance = false;
        AssetProvenance Provenance;
    };

    struct AssetManifestResolveResult
    {
        AssetManifestResolveStatus Status = AssetManifestResolveStatus::InvalidRequest;
        AssetCookedReference Reference;

        [[nodiscard]] bool ShouldUseCooked() const noexcept
        {
            return Status == AssetManifestResolveStatus::CookedReferenceFound;
        }

        [[nodiscard]] bool ShouldUseLooseFallback() const noexcept
        {
            return Status == AssetManifestResolveStatus::LooseFallbackManifestMissing ||
                   Status == AssetManifestResolveStatus::LooseFallbackVariantMissing;
        }
    };

    struct AssetFallbackDecision
    {
        AssetFallbackAction Action = AssetFallbackAction::Fail;
        AssetCookedFailureKind FailureKind = AssetCookedFailureKind::Unknown;
        bool bRequiresExplicitLog = false;
        Container::AnsiString LogicalPath;
        Container::AnsiString CookedPackage;
        Container::AnsiString EntryName;
        Container::AnsiString Reason;

        [[nodiscard]] bool ShouldUseLoose() const noexcept
        {
            return Action == AssetFallbackAction::UseLoose;
        }
    };

    [[nodiscard]] bool TryParseAssetKind(Container::AnsiStringView text, AssetKind &outKind);
    [[nodiscard]] Container::AnsiString GetAssetKindName(AssetKind kind);
    [[nodiscard]] bool TryParseAssetHashHex(Container::AnsiStringView text, uint64_t &outHash);
    [[nodiscard]] Container::AnsiString FormatAssetHashHex(uint64_t hash);
    [[nodiscard]] bool TryParseAssetPackageFourCCText(Container::AnsiStringView text, AssetPackageFourCC &outFourCC);
    [[nodiscard]] Container::AnsiString FormatAssetPackageFourCCText(AssetPackageFourCC fourCC);

#if NORVES_ENABLE_STATS
    struct AssetManifestIndexStats
    {
        size_t ReferenceCount = 0;
        size_t SlotCount = 0;
        uint64_t TotalProbes = 0;
        size_t MaxProbes = 0;
    };
#endif

    class AssetManifest
    {
    public:
        static constexpr const char *DefaultVariant = "default";

        AssetManifest() = default;

        void Reset();

        [[nodiscard]] bool LoadFromJsonText(const Container::String &jsonText, Container::AnsiStringView sourceName = {});
        [[nodiscard]] bool LoadFromJsonUtf8(Container::Span<const uint8_t> bytes, Container::AnsiStringView sourceName = {});
        [[nodiscard]] AssetManifestParseStatus GetParseStatus() const noexcept { return m_ParseStatus; }
        [[nodiscard]] const Container::AnsiString &GetParseError() const noexcept { return m_ParseError; }
        [[nodiscard]] bool IsLoaded() const noexcept { return m_bLoaded; }
        [[nodiscard]] size_t GetReferenceCount() const noexcept;
        [[nodiscard]] const AssetCookedReference& GetReference(size_t index) const noexcept;
#if NORVES_ENABLE_STATS
        // 全参照を一度ずつ検索したときに調べる枠の数を集計する。
        [[nodiscard]] AssetManifestIndexStats ComputeIndexStats() const;
#endif

        [[nodiscard]] AssetManifestResolveResult Resolve(Container::AnsiStringView logicalPath,
                                                         AssetKind kind,
                                                         Container::AnsiStringView variant = DefaultVariant) const;

        [[nodiscard]] static AssetManifestResolveResult MakeManifestMissingFallback(Container::AnsiStringView logicalPath,
                                                                                    AssetKind kind,
                                                                                    Container::AnsiStringView variant = DefaultVariant);

        [[nodiscard]] static AssetFallbackDecision DecideCookedFailureFallback(const AssetCookedReference &reference,
                                                                               AssetCookedFailureKind failureKind,
                                                                               AssetFallbackMode fallbackMode,
                                                                               Container::AnsiStringView reason = {});

    private:
        template <typename Char>
        bool LoadFromDocument(const JsonDocument *document, Container::AnsiStringView sourceName,
                              Container::Span<const Char> jsonText);
        void SetParseFailure(AssetManifestParseStatus status, Container::AnsiStringView message);

        AssetManifestParseStatus m_ParseStatus = AssetManifestParseStatus::ParseError;
        Container::AnsiString m_ParseError;
        bool m_bLoadAttempted = false;
        bool m_bLoaded = false;
        struct ReferenceTable;
        Container::TSharedPtr<const ReferenceTable> m_ReferenceTable;
    };
}
