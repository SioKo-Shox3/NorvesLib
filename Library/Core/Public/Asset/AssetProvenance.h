#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonValue;
}

namespace NorvesLib::Core::Asset
{
    inline constexpr size_t AssetProvenanceMaxStringLength = 1024;
    inline constexpr size_t AssetProvenanceMaxArraySize = 64;

    enum class AssetProvenanceOrigin : uint8_t
    {
        Unset,
        AiGenerated,
        HumanMade,
        ThirdParty,
        Mixed
    };

    enum class AssetProvenanceToolRole : uint8_t
    {
        Unset,
        Image,
        Shape,
        Texture,
        Rig,
        Weights,
        Motion,
        Audio,
        Other
    };

    enum class AssetProvenanceCommercial : uint8_t
    {
        Unset,
        Yes,
        No,
        Unknown
    };

    enum class AssetProvenanceTrainingStatus : uint8_t
    {
        Unset,
        Clear,
        TermsApply,
        Unverified
    };

    struct AssetProvenanceTool
    {
        AssetProvenanceToolRole Role = AssetProvenanceToolRole::Unset;
        Container::AnsiString Name;
        Container::AnsiString Version;
        Container::AnsiString File;
        Container::AnsiString License;
        Container::AnsiString Page;

        bool operator==(const AssetProvenanceTool&) const = default;
    };

    struct AssetProvenanceRecord
    {
        Container::AnsiString Path;
        Container::AnsiString Hash;

        bool operator==(const AssetProvenanceRecord&) const = default;
    };

    struct AssetProvenanceInput
    {
        Container::AnsiString Kind;
        Container::AnsiString Path;
        Container::AnsiString Hash;

        bool operator==(const AssetProvenanceInput&) const = default;
    };

    struct AssetProvenancePostprocess
    {
        Container::AnsiString Tool;
        Container::AnsiString Script;
        Container::AnsiString Args;
        Container::AnsiString InputHash;
        Container::AnsiString OutputHash;

        bool operator==(const AssetProvenancePostprocess&) const = default;
    };

    struct AssetProvenanceLicense
    {
        Container::AnsiString Id;
        AssetProvenanceCommercial Commercial = AssetProvenanceCommercial::Unset;
        Container::AnsiString Attribution;
        Container::AnsiString NotesRef;

        bool operator==(const AssetProvenanceLicense&) const = default;
    };

    struct AssetProvenanceTrainingData
    {
        Container::AnsiString Name;
        AssetProvenanceTrainingStatus Status = AssetProvenanceTrainingStatus::Unset;
        Container::AnsiString Ref;

        bool operator==(const AssetProvenanceTrainingData&) const = default;
    };

    // 資産の生成元とライセンス。任意の文字列と配列は空なら省略する。
    struct AssetProvenance
    {
        uint32_t Schema = 0;
        AssetProvenanceOrigin Origin = AssetProvenanceOrigin::Unset;
        Container::AnsiString Created;
        Container::VariableArray<AssetProvenanceTool> Tools;
        Container::VariableArray<AssetProvenanceRecord> Records;
        Container::VariableArray<AssetProvenanceInput> Inputs;
        Container::VariableArray<AssetProvenancePostprocess> Postprocess;
        Container::AnsiString OutputHash;
        AssetProvenanceLicense License;
        Container::VariableArray<AssetProvenanceTrainingData> TrainingData;

        bool operator==(const AssetProvenance&) const = default;
    };

    // 失敗時は出力を変更せず、error に欄の場所と理由を返す。
    [[nodiscard]] bool TryParseAssetProvenance(const JsonValue& value, AssetProvenance& outProvenance,
                                               Container::AnsiString& error);
    [[nodiscard]] bool ValidateAssetProvenance(const AssetProvenance& provenance, Container::AnsiString& error);
    [[nodiscard]] bool TryWriteAssetProvenanceJson(const AssetProvenance& provenance, Container::AnsiString& outJson,
                                                   Container::AnsiString& error);
}
