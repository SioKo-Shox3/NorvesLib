// texture spec v1の入力を共通管理controllerへ適合する。独立した公開・増分判断は置かない。
#include "TextureAssetSetCook.h"
#include "TextureAssetSetSpec.h"
#include "TextureAssetSetGenerators.h"
#include "CookerRevisions.h"
#include "CookStateFile.h"
#include "CookManagedTransactionController.h"
#include "CookManagedStoreInitialization.h"
#include "CookManagedOutputs.h"
#include "ProvenanceSidecar.h"
#include "CookOutputSetGuard.h"
#include "CookOutputPaths.h"
#include "CookPathIdentity.h"
#include "MeshCooker.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/FurMaterialJson.h"
#include "Text/JsonDocument.h"
#include "Text/UnicodeText.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <exception>
#include <utility>
namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Text = Core::Container::AnsiString;
        using Bytes = Core::Container::VariableArray<uint8_t>;
        using Result = TextureAssetSetCookResult;
        namespace Paths = Detail::CookOutputPaths;
        constexpr char ErrorPrefix[] = "texture_asset_set: ";

        Text WithoutErrorPrefix(const Text& reason)
        {
            constexpr size_t length = sizeof(ErrorPrefix) - 1;
            return std::strncmp(reason.c_str(), ErrorPrefix, length) == 0 ? reason.substr(length) : reason;
        }

        Result Fail(Text& error, const char* code)
        {
            error = ErrorPrefix;
            error.append(code);
            return Result::Error;
        }
        bool ReadBytes(const std::filesystem::path& path, Bytes& bytes, uint64_t maxSize)
        {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            const auto size = file.tellg();
            if (!file || size <= 0 || static_cast<uintmax_t>(size) > maxSize)
            {
                return false;
            }
            bytes.resize(static_cast<size_t>(size));
            file.seekg(0);
            file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            return file && file.peek() == std::char_traits<char>::eof() && !file.bad();
        }
        Result ObservationFailure(CookManagedStoreResult result)
        {
            switch (result)
            {
            case CookManagedStoreResult::NeedsRecovery:
                return Result::NeedsRecovery;
            case CookManagedStoreResult::Busy:
                return Result::Busy;
            case CookManagedStoreResult::Conflict:
                return Result::Conflict;
            default:
                return Result::Error;
            }
        }
        struct CookReportSource
        {
            uint64_t Size = 0, ContentHash = 0;
            Core::Container::VariableArray<uint32_t> CookedImages;
        };
        struct CookReportContext
        {
            std::filesystem::path Manifest;
            Core::Container::VariableArray<SingleAssetCookRequest> Assets;
            Core::Container::VariableArray<CookReportSource> Sources;
            Core::Container::VariableArray<Text> AvailableTextures;

            void AddTexture(const Core::Asset::AssetCookedReference& reference)
            {
                if (reference.Kind == Core::Asset::AssetKind::Texture)
                {
                    AvailableTextures.push_back(reference.LogicalPath);
                }
            }
        };

        void PrepareTextureReport(CookReportContext& context, const std::filesystem::path& manifest,
                                  Core::Container::Span<const CookPreparedPlan> plans)
        {
            try
            {
                context.Sources.resize(plans.size());
                for (size_t i = 0; i < plans.size(); ++i)
                {
                    const auto& files = plans[i].Context.Dependencies.Files;
                    if (!files.empty() && files[0].Role == CookDependencyRole::Source && files[0].bPresent)
                    {
                        context.Sources[i] = {files[0].Size, files[0].ContentHash, plans[i].CookedImages};
                    }
                    for (const auto& output : plans[i].Outputs)
                    {
                        context.AddTexture(output.ExpectedIdentity);
                    }
                }
                context.Manifest = manifest;
            }
            catch (...)
            {
                // 計画の一部しか読めなかった場合は照合しない。
                context.Manifest.clear();
            }
        }

        bool ReadVerifiedReportSource(const std::filesystem::path& path, const CookReportSource& source, Bytes& bytes)
        {
            return ReadBytes(path, bytes, source.Size) && bytes.size() == source.Size &&
                   Core::Asset::ComputeAssetPackagePayloadHash(bytes.data(), bytes.size()) == source.ContentHash;
        }

        void PopulateMissingTextures(CookReportContext& context, CookBatchReport& report)
        {
            auto& available = context.AvailableTextures;
            try
            {
                if (context.Manifest.empty())
                {
                    return;
                }
                // 初回の予算超過では runtime ごと未作成なので、計画の出力だけで照合する。
                if (std::filesystem::exists(context.Manifest))
                {
                    Bytes bytes;
                    Core::Asset::AssetManifest manifest;
                    Text error;
                    if (!ReadBytes(context.Manifest, bytes, MaximumCookStateBytes) ||
                        !Detail::ManagedTransaction::LoadManifest({bytes.data(), bytes.size()}, manifest, error))
                    {
                        return;
                    }
                    for (size_t i = 0; i < manifest.GetReferenceCount(); ++i)
                    {
                        context.AddTexture(manifest.GetReference(i));
                    }
                }
                std::sort(available.begin(), available.end());
            }
            catch (...)
            {
                // 公開済みの manifest を確認できなければ全行を不明のままにする。
                return;
            }
            for (size_t i = 0; i < report.Assets.size(); ++i)
            {
                auto& row = report.Assets[i];
                auto& anomalies = row.Metrics.Anomalies;
                if (!anomalies.bAnalyzed)
                {
                    continue;
                }
                try
                {
                    const auto& asset = context.Assets[i];
                    Bytes bytes;
                    if (!ReadVerifiedReportSource(asset.InputPath, context.Sources[i], bytes))
                    {
                        continue;
                    }
                    if (asset.Format == "nvmesh.v0.mesh3d.pnt.u32.clustered" ||
                        IsSupportedSkeletalCookFormat(asset.Format))
                    {
                        Text error;
                        anomalies.bTextureReferencesKnown = CollectModelV0TextureReferences(
                            bytes, row.LogicalPath, context.Sources[i].CookedImages, anomalies.ReferencedTextures, error);
                    }
                    if (!anomalies.bTextureReferencesKnown)
                    {
                        continue;
                    }
                    Core::Container::VariableArray<Text> missing;
                    for (const auto& texture : anomalies.ReferencedTextures)
                    {
                        if (!std::binary_search(available.begin(), available.end(), texture))
                        {
                            missing.push_back(texture);
                        }
                    }
                    row.MissingTextures = std::move(missing);
                    row.bMissingTexturesKnown = true;
                }
                catch (...)
                {
                    // この行だけを不明のままにして、ほかの行の照合を続ける。
                }
            }
        }

        bool ResolveEntrySource(const TextureAssetSetEntry& entry, const std::filesystem::path& sourceRoot,
                                std::filesystem::path& path, Text& error)
        {
            const auto rawSource = std::filesystem::u8path(entry.SourcePath.begin(), entry.SourcePath.end());
            return Detail::ResolveTextureCliPath(rawSource, sourceRoot, path, error);
        }

        bool CollectMaterialTextures(const TextureAssetSetSpec& spec, const std::filesystem::path& sourceRoot,
                                     SingleAssetCookRequest& single, Text& error)
        {
            Bytes json;
            if (!ReadBytes(single.InputPath, json, SIZE_MAX))
            {
                error = "材質の JSON を読み込めません。材質=" + single.LogicalPath;
                return false;
            }
            Core::Asset::FurMaterialDesc material;
            Text reason;
            if (!Core::Asset::ParseFurMaterialJson(json, material, reason))
            {
                error = "材質の JSON が不正です。材質=" + single.LogicalPath + " " + reason;
                return false;
            }
            for (const auto& reference : material.Textures)
            {
                if (reference.LogicalPath.empty())
                {
                    continue;
                }
                // spec と材質の JSON はどちらも読み込み時に論理パスを正規化する。
                const auto found = std::find_if(spec.Textures.begin(), spec.Textures.end(),
                                                [&](const TextureAssetSetEntry& entry)
                {
                    return entry.Kind == "texture" && entry.Variant == single.Variant &&
                           entry.LogicalPath == reference.LogicalPath;
                });
                if (found == spec.Textures.end())
                {
                    error = "同じ asset-set に参照先のテクスチャがありません。材質=" + single.LogicalPath +
                            " 参照先=" + reference.LogicalPath + " variant=" + single.Variant;
                    return false;
                }
                MaterialTextureInput input;
                input.LogicalPath = found->LogicalPath;
                input.Format = found->Format;
                if (!ResolveEntrySource(*found, sourceRoot, input.SourcePath, reason))
                {
                    error = "元画像のパスが不正です。材質=" + single.LogicalPath +
                            " 参照先=" + reference.LogicalPath + " " + WithoutErrorPrefix(reason);
                    return false;
                }
                single.MaterialTextures.push_back(std::move(input));
            }
            return true;
        }

        void AppendNumber(Text& text, size_t value)
        {
            char digits[32];
            const auto converted = std::to_chars(digits, digits + sizeof(digits), value);
            text.append(digits, static_cast<size_t>(converted.ptr - digits));
        }

        Result InvalidSpecField(const TextureAssetSetResult& parsed, Text& error)
        {
            error = ErrorPrefix;
            error.append("invalid spec field ");
            error.append(parsed.Field);
            if (!parsed.UnknownKeyPath.empty())
            {
                error.push_back(' ');
                error.append(parsed.UnknownKeyPath);
            }
            if (parsed.TextureIndex != SIZE_MAX)
            {
                error.append(" index=");
                AppendNumber(error, parsed.TextureIndex);
            }
            if (!parsed.Detail.empty())
            {
                error.append(": ");
                error.append(parsed.Detail);
            }
            return Result::Error;
        }

#if defined(_WIN32)
        bool LoadEntryProvenance(const TextureAssetSetEntry& entry, const std::filesystem::path& specPath,
                                 const std::filesystem::path& sourceRoot, SingleAssetCookRequest& single, Text& reason)
        {
            if (entry.bHasProvenance)
            {
                single.Provenance.bPresent = true;
                single.Provenance.Value = entry.Provenance;
                return true;
            }
            if (entry.ProvenanceRef.empty())
            {
                return LoadCookProvenance(single.InputPath, {}, single.Provenance, reason);
            }

            const auto ref = std::filesystem::u8path(entry.ProvenanceRef.begin(), entry.ProvenanceRef.end());
            std::filesystem::path path;
            if (!Detail::ResolveTextureCliPath(ref, specPath.parent_path(), path, reason))
            {
                reason = "記録ファイルのパスが不正です。 " + WithoutErrorPrefix(reason);
                return false;
            }
            // 親を一階層ずつ比べ、名前の先頭だけが一致する別のフォルダを除く。
            auto parent = path.parent_path();
            while (!Paths::SamePath(parent, sourceRoot))
            {
                if (parent == parent.root_path())
                {
                    reason = "記録ファイルがソースのルートフォルダの外にあります。";
                    return false;
                }
                parent = parent.parent_path();
            }
            if (!Paths::NoReparse(path))
            {
                reason = "記録ファイルのパスにリンクやジャンクションがあるか、パスを確認できません。";
                return false;
            }
            // 大文字と小文字を区別するフォルダでは、表記の違うルートが別の実体を指すことがある。
            if (parent != sourceRoot && parent != parent.root_path())
            {
                Detail::CookPathIdentity root, actual;
                if (!Detail::ObserveCookDirectoryIdentity(sourceRoot, root, reason) ||
                    !Detail::ObserveCookDirectoryIdentity(parent, actual, reason) || !root.bPresent || !actual.bPresent ||
                    Detail::CompareCookFileIdentity(root, actual) != 0)
                {
                    reason = "記録ファイルがソースのルートフォルダ内にあることを確認できません。";
                    return false;
                }
            }
            return LoadCookProvenance(single.InputPath, path, single.Provenance, reason);
        }
#endif

        bool ReplaceOutOfRangeNumbers(Bytes& bytes, size_t cursor)
        {
            using Core::TextDetail::IsJsonDigit;
            bool replaced = false;
            while (cursor < bytes.size())
            {
                const auto ch = bytes[cursor++];
                if (ch == '"')
                {
                    while (cursor < bytes.size())
                    {
                        const auto unit = bytes[cursor++];
                        if (unit == '"')
                        {
                            break;
                        }
                        if (unit == '\\' && cursor < bytes.size())
                        {
                            ++cursor;
                        }
                    }
                    continue;
                }
                if (ch != '-' && !IsJsonDigit(ch))
                {
                    continue;
                }

                const size_t start = cursor - 1;
                const size_t integer = ch == '-' ? cursor : start;
                // from_chars が受け付ける先頭の余分な 0 や小数部のない小数点は JSON では不正。
                if (integer == bytes.size() || !IsJsonDigit(bytes[integer]) ||
                    (bytes[integer] == '0' && integer + 1 < bytes.size() && IsJsonDigit(bytes[integer + 1])))
                {
                    return false;
                }
                while (cursor < bytes.size())
                {
                    const auto unit = bytes[cursor];
                    if (unit == '.' && (cursor + 1 == bytes.size() || !IsJsonDigit(bytes[cursor + 1])))
                    {
                        return false;
                    }
                    if (!IsJsonDigit(unit) && unit != '.' && unit != 'e' && unit != 'E' && unit != '+' && unit != '-')
                    {
                        break;
                    }
                    ++cursor;
                }
                const auto* begin = reinterpret_cast<const char*>(bytes.data() + start);
                const auto* end = begin + (cursor - start);
                double value = 0;
                const auto parsed = std::from_chars(begin, end, value, std::chars_format::general);
                if (parsed.ec == std::errc::result_out_of_range && parsed.ptr == end && cursor - start >= 2)
                {
                    // 割合の検査で必ず拒否される値にし、後続の文字の位置を保つ。
                    bytes[start] = '-';
                    bytes[start + 1] = '2';
                    std::fill(bytes.data() + start + 2, bytes.data() + cursor, ' ');
                    replaced = true;
                }
            }
            return replaced;
        }

        Result DiagnoseInvalidSpecJson(const Bytes& bytes, size_t bom, Text& error)
        {
            // 写しは診断だけに使う。読み直せても元の spec は必ず拒否する。
            Bytes copy = bytes;
            Core::JsonDocument document;
            if (ReplaceOutOfRangeNumbers(copy, bom) &&
                Core::JsonDocument::TryParseUtf8({copy.data() + bom, copy.size() - bom}, document))
            {
                TextureAssetSetSpec discarded;
                const auto parsed = ParseTextureAssetSetSpec(document.GetRoot(), discarded, true);
                // settings 以外の欄での桁あふれは従来どおり JSON のエラーとして扱う。
                const Core::Container::AnsiStringView field = parsed.Field;
                const bool settings = field.compare("settings") == 0 || field.find("settings.") == 0 ||
                                      !parsed.UnknownKeyPath.empty();
                if (!parsed.Succeeded() && settings)
                {
                    return InvalidSpecField(parsed, error);
                }
            }
            return Fail(error, "invalid_spec_json");
        }

        Result CookImpl(const TextureAssetSetCookRequest& request, CookManagedBootstrapOutcome& out, Text& error,
                        CookReportContext& reportContext)
        {
#if !defined(_WIN32)
            (void)request;
            (void)out;
            (void)reportContext;
            return Fail(error, "windows_required");
#else
            if (request.SpecPath.empty() || request.RuntimeRoot.empty())
            {
                return Fail(error, "spec_and_runtime_required");
            }
            const auto cwd = std::filesystem::current_path();
            std::filesystem::path specPath, sourceRoot, runtime, manifest;
            if (!Detail::ResolveTextureCliPath(request.SpecPath, cwd, specPath, error) ||
                !Detail::ResolveTextureCliPath(request.RuntimeRoot, cwd, runtime, error) ||
                !Detail::ResolveTextureCliPath(request.SourceRoot.empty() ? cwd : request.SourceRoot, cwd, sourceRoot,
                                               error, true) ||
                !Detail::ResolveTextureCliPath(request.ManifestPath.empty() ? runtime / "manifest.json"
                                                                            : request.ManifestPath,
                                               cwd, manifest, error))
            {
                return Result::Error;
            }
            Text runtimeText, manifestName;
            if (!Paths::AsciiPath(runtime, runtimeText) || !Paths::AsciiPath(manifest.filename(), manifestName) ||
                !Paths::SamePath(manifest.parent_path(), runtime) || !Paths::SafeOutputName(manifestName))
            {
                return Fail(error, "manifest_and_runtime_scope");
            }
            CookOwnerResolveRequest owner{specPath, runtime, manifestName};
            CookManagedStoreObservation observation;
            auto observed = ObserveCookManagedStore(owner, observation, error);
            if (observed != CookManagedStoreResult::Observed && observed != CookManagedStoreResult::StoreMissing)
            {
                return ObservationFailure(observed);
            }
            // 固定pendingの検査後に初めてsource内容とspec JSONを読む。
            if (!std::filesystem::is_directory(sourceRoot) || !Paths::NoReparse(sourceRoot))
            {
                return Fail(error, "source_root_missing_or_reparse");
            }
            Bytes bytes;
            if (!ReadBytes(specPath, bytes, MaximumCookStateBytes))
            {
                return Fail(error, "spec_read_or_size");
            }
            const size_t bom = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
            Core::JsonDocument document;
            if (!Core::JsonDocument::TryParseUtf8({bytes.data() + bom, bytes.size() - bom}, document))
            {
                return DiagnoseInvalidSpecJson(bytes, bom, error);
            }
            TextureAssetSetSpec spec;
            const auto parsed = ParseTextureAssetSetSpec(document.GetRoot(), spec, true);
            if (!parsed.Succeeded())
            {
                return InvalidSpecField(parsed, error);
            }
            if (spec.Version == 1 && request.bWarnBudget)
            {
                return Fail(error, "warn_budget_requires_spec_v2");
            }
            document.Reset();
            if (request.Report && spec.Version == 2)
            {
                request.Report->bEnabled = true;
                request.Report->bWarnBudget = request.bWarnBudget;
                request.Report->RuntimeRoot = runtime;
            }
            Core::Container::VariableArray<CookGeneratorRecord> records;
            if (request.bRunGenerators && !spec.Generators.empty())
            {
                Core::Container::VariableArray<CookGeneratorRecord> previous;
                if (observed == CookManagedStoreResult::Observed && observation.bRuntimeRootClaimed &&
                    observation.Owner.bFinalRuntimeRootPresent)
                {
                    CookStateFileRequest stateScope;
                    stateScope.RuntimeRoot = observation.Owner.FinalRuntimeRootLocator;
                    stateScope.StatePath = stateScope.RuntimeRoot.parent_path() / Detail::ManagedStoreNative::StoreLeaf /
                                           Detail::ManagedTransaction::StateLeaf(observation.CurrentRootClaimId);
                    stateScope.ExpectedBinding = observation.Owner.ExpectedBinding;
                    CookOwnedState state;
                    const auto loaded = LoadCookOwnedState(stateScope, state, error);
                    if (loaded == CookStateLoadResult::Missing)
                    {
                        return Fail(error, "generator_state_missing");
                    }
                    if (loaded == CookStateLoadResult::Error)
                    {
                        return Result::Error;
                    }
                    // 生成処理がファイルを書き出す前に、更新時と同じマニフェストの記録を検査する。
                    const auto manifestPath = stateScope.RuntimeRoot /
                        Detail::ManagedTransaction::Leaf(stateScope.ExpectedBinding.ManifestName);
                    Bytes manifestBytes;
                    Core::Asset::AssetManifest existing;
                    Text parseError;
                    if (ReadBytes(manifestPath, manifestBytes, MaximumCookStateBytes) &&
                        !Detail::ManagedTransaction::LoadManifest({manifestBytes.data(), manifestBytes.size()},
                                                                  existing, parseError) &&
                        existing.GetParseStatus() == Core::Asset::AssetManifestParseStatus::InvalidProvenance)
                    {
                        error = std::move(parseError);
                        return Result::Error;
                    }
                    previous = std::move(state.Generators);
                }
                TextureAssetSetGeneratorRunResult ran;
                Text runError;
                const bool succeeded = RunTextureAssetSetGenerators(
                    {sourceRoot, runtime, specPath, spec.Generators, previous}, ran, runError);
                if (request.Report)
                {
                    request.Report->Generators = std::move(ran.Rows);
                }
                if (!succeeded)
                {
                    error = ErrorPrefix;
                    error.append(WithoutErrorPrefix(runError));
                    return Result::Error;
                }
                records = std::move(ran.Records);
            }
            Core::Container::VariableArray<CookAssetBudget> budgets;
            // managed が借りる配列を、結果にかかわらずレポートの照合まで保持する。
            auto& assets = reportContext.Assets;
            Core::Container::VariableArray<uint64_t> revisions;
            Core::Container::VariableArray<CookPreparedPlan> plans;
            for (const auto& entry : spec.Textures)
            {
                const uint64_t revision = CookerRevisionForKind(entry.Kind);
                if (revision == 0)
                {
                    return Fail(error, "unknown_cooker_kind");
                }
                SingleAssetCookRequest single;
                if (!ResolveEntrySource(entry, sourceRoot, single.InputPath, error))
                {
                    return Result::Error;
                }
                Text package = spec.PackageRoot;
                package.push_back('/');
                package.append(entry.PackageName);
                if (!Paths::SafeOutputName(package))
                {
                    return Fail(error, "unsafe_package_name");
                }
                single.PackagePath = runtime / package.c_str();
                single.ManifestPath = manifest;
                single.LogicalPath = entry.LogicalPath;
                single.Kind = entry.Kind == "skeletal" ? Text("model") : entry.Kind;
                budgets.push_back(entry.Budget);
                single.EntryName = entry.EntryName;
                single.EntryTypeText = entry.EntryType;
                single.Format = entry.Format;
                single.Variant = entry.Variant;
                if (single.Kind == "material" && !CollectMaterialTextures(spec, sourceRoot, single, error))
                {
                    return Result::Error;
                }
                single.Video = entry.Video;
                single.SkeletalDecode = entry.SkeletalDecode;
                single.ClipJointNodes = entry.JointNodes;
                if (!entry.SkeletonPath.empty())
                {
                    if (!Detail::ResolveTextureCliPath(
                            std::filesystem::u8path(entry.SkeletonPath.begin(), entry.SkeletonPath.end()), sourceRoot,
                            single.RetargetSkeletonPath, error) ||
                        !Detail::ResolveTextureCliPath(
                            std::filesystem::u8path(entry.RoleProfilePath.begin(), entry.RoleProfilePath.end()),
                            sourceRoot, single.RetargetProfilePath, error))
                    {
                        return Result::Error;
                    }
                    single.RetargetSourceClip = entry.SourceClip;
                    single.RetargetClipName = entry.ClipName;
                }
                single.AssetSetEmission = spec.Emission;
                Text reason;
                if (!LoadEntryProvenance(entry, specPath, sourceRoot, single, reason))
                {
                    if (!entry.ProvenanceRef.empty())
                    {
                        return InvalidSpecField({TextureAssetSetError::InvalidValue, assets.size(), "provenance_ref",
                                                 {}, std::move(reason)}, error);
                    }
                    error = ErrorPrefix;
                    error += "生成元の記録を読めません。資産=" + single.LogicalPath + " " + reason;
                    return Result::Error;
                }
                CookPreparedPlan plan;
                if (!PrepareCookOutputPlan(single, revision, nullptr, plan, error))
                {
                    return Result::Error;
                }
                const auto& files = plan.Context.Dependencies.Files;
                if (files.empty() || files[0].Role != CookDependencyRole::Source || !files[0].bPresent)
                {
                    return Fail(error, "missing_source_snapshot");
                }
                CompareCookProvenanceSource(single.Provenance, files[0].ContentHash);
                plan.Context.Request.Provenance = single.Provenance;
                plans.push_back(std::move(plan));
                assets.push_back(std::move(single));
                revisions.push_back(revision);
            }
            if (!ValidateCookOutputSet(plans, {&specPath, 1}, error))
            {
                return Result::Error;
            }
            CookManagedBootstrapRequest managed{owner, assets, bytes};
            if (spec.Version == 2)
            {
                managed.Budgets = budgets;
                managed.Report = request.Report;
            }
            size_t missing = 0, stale = 0;
            for (const auto& plan : plans)
            {
                const auto& asset = plan.Context.Request;
                WarnCookProvenance(asset.LogicalPath, asset.Provenance);
                missing += !asset.Provenance.bPresent;
                stale += asset.Provenance.bStale;
            }
            if ((request.bRequireProvenance && missing) || (request.bStrictProvenance && stale))
            {
                if (!Detail::ManagedTransaction::InitializeCookReport(managed, plans, error))
                {
                    return Result::Error;
                }
                error = ErrorPrefix;
                if (request.bRequireProvenance && missing)
                {
                    error += "生成元の記録がない資産が ";
                    AppendNumber(error, missing);
                    error += " 件あります（--require-provenance）。";
                }
                if (request.bStrictProvenance && stale)
                {
                    error += "output_hash が主ファイルと一致しない資産が ";
                    AppendNumber(error, stale);
                    error += " 件あります（--strict-provenance）。";
                }
                return Result::Error;
            }
            if (observed == CookManagedStoreResult::StoreMissing)
            {
                const auto initialized = InitializeNewCookManagedStore(owner, observation, error);
                switch (initialized)
                {
                case CookManagedStoreInitializationResult::Created:
                case CookManagedStoreInitializationResult::StoreExists:
                    break;
                case CookManagedStoreInitializationResult::NeedsRecovery:
                    return Result::NeedsRecovery;
                case CookManagedStoreInitializationResult::PublishedButError:
                    return Result::StorePublishedButError;
                case CookManagedStoreInitializationResult::Busy:
                    return Result::Busy;
                case CookManagedStoreInitializationResult::Conflict:
                    return Result::Conflict;
                default:
                    return Result::Error;
                }
            }
            observed = ObserveCookManagedStore(owner, observation, error);
            if (observed != CookManagedStoreResult::Observed)
            {
                return ObservationFailure(observed);
            }
            managed.bLegacyTextureManifest = spec.Version == 1;
            managed.CookerRevisions = revisions;
            managed.Jobs = request.Jobs;
            managed.bForce = request.bForce;
            managed.bPrune = request.bPrune;
            if (request.bRunGenerators)
            {
                managed.Generators = &records;
            }
            if (spec.Version == 2)
            {
                PrepareTextureReport(reportContext, manifest, plans);
                managed.TotalBudget = spec.TotalBudget;
            }
            CookManagedBootstrapOutcome candidate;
            const auto finish = [&](Result result)
            {
                out = std::move(candidate);
                return result;
            };
            if (observation.Owner.bFinalRuntimeRootPresent && observation.bRuntimeRootClaimed)
            {
                switch (UpdateCookManagedAssetSet(managed, candidate, error))
                {
                case CookManagedUpdateResult::NoChange:
                    return finish(Result::NoChange);
                case CookManagedUpdateResult::Updated:
                    return finish(Result::Updated);
                case CookManagedUpdateResult::NeedsRecovery:
                    return Result::NeedsRecovery;
                case CookManagedUpdateResult::CommittedButError:
                    return Result::CommittedButError;
                case CookManagedUpdateResult::Busy:
                    return Result::Busy;
                case CookManagedUpdateResult::Conflict:
                    return Result::Conflict;
                default:
                    return Result::Error;
                }
            }
            if (observation.Owner.bFinalRuntimeRootPresent || observation.bRuntimeRootClaimed)
            {
                return Fail(error, "unclaimed_runtime");
            }
            switch (BootstrapCookManagedAssetSet(managed, candidate, error))
            {
            case CookManagedBootstrapResult::Created:
                return finish(Result::Created);
            case CookManagedBootstrapResult::NeedsRecovery:
                return Result::NeedsRecovery;
            case CookManagedBootstrapResult::CommittedButError:
                return Result::CommittedButError;
            case CookManagedBootstrapResult::Busy:
                return Result::Busy;
            case CookManagedBootstrapResult::Conflict:
                return Result::Conflict;
            default:
                return Result::Error;
            }
#endif
        }
    } // 名前空間
    bool Detail::ResolveTextureCliPath(const std::filesystem::path& path, const std::filesystem::path& cwd,
                                       std::filesystem::path& out, Text& error, bool bDirectory)
    {
#if !defined(_WIN32)
        (void)path;
        (void)cwd;
        (void)out;
        (void)bDirectory;
        Fail(error, "windows_required");
        return false;
#else
        if (path.empty() || (path.has_root_path() && !path.is_absolute()))
        {
            Fail(error, "drive_relative_or_empty_path");
            return false;
        }
        const auto absolute = path.is_absolute() ? path : cwd / path;
        if (!Paths::LocalDrivePath(absolute))
        {
            Fail(error, "local_drive_required");
            return false;
        }
        // dotを畳む前に各実componentを共有validatorで検査する。CON/../safe等も拒否する。
        size_t components = 0;
        for (const auto& part : absolute.relative_path())
        {
            if (++components > MaximumCookLocatorComponents)
            {
                Fail(error, "path_component_limit");
                return false;
            }
            if (part == "." || part == ".." || (bDirectory && part.empty()))
            {
                continue;
            }
            std::filesystem::path checked;
            if (!NormalizeCookGuardLocator(absolute.root_path() / part, checked, error))
            {
                return false;
            }
        }
        auto normalized = absolute.lexically_normal();
        if (bDirectory)
        {
            while (normalized != normalized.root_path() && !normalized.has_filename())
            {
                normalized = normalized.parent_path();
            }
        }
        if (normalized == normalized.root_path())
        {
            out = normalized;
            return true;
        }
        return NormalizeCookGuardLocator(normalized, out, error);
#endif
    }
    TextureAssetSetCookResult CookTextureAssetSetWithOutcome(const TextureAssetSetCookRequest& request,
                                                             CookManagedBootstrapOutcome& out, Text& error)
    {
        error.clear();
        Result result = Result::Error;
        bool cookFailed = false;
        Text reportError;
        try
        {
            CookBatchReport local;
            auto selected = request;
            selected.Report = request.Report ? request.Report : &local;
            *selected.Report = {};
            CookReportContext reportContext;
            result = CookImpl(selected, out, error, reportContext);
            auto& report = *selected.Report;
            cookFailed = result != Result::Created && result != Result::Updated && result != Result::NoChange;
            if (cookFailed && report.BudgetErrors && !report.bWarnBudget)
            {
                result = Result::BudgetExceeded;
            }
            if (report.bEnabled && reportContext.Assets.size() == report.Assets.size())
            {
                PopulateMissingTextures(reportContext, report);
            }
            report.bFailed = cookFailed;
            report.Error = error;
            if (WriteCookBatchReport(report, reportError))
            {
                return result;
            }
            if (!cookFailed)
            {
                error = reportError;
                return Result::CommittedButError;
            }
        }
        catch (const std::exception&)
        {
            if (!cookFailed)
            {
                return Fail(error, "adapter_exception");
            }
            Fail(reportError, "adapter_exception");
        }
        const bool needsRecoveryOrHasSavedState = result == Result::NeedsRecovery ||
                                                  result == Result::StorePublishedButError ||
                                                  result == Result::CommittedButError;
        if (needsRecoveryOrHasSavedState && reportError.empty())
        {
            reportError = "cook_report: レポートの保存先を確認できませんでした";
        }
        error += "; report: " + reportError;
        // CLIで復旧手順や保存済みの状態、予算超過を伝えるため、該当する結果だけを保つ。
        if (needsRecoveryOrHasSavedState || result == Result::BudgetExceeded)
        {
            return result;
        }
        return Result::Error;
    }
    bool CookTextureAssetSet(const TextureAssetSetCookRequest& request, Text& error)
    {
        CookManagedBootstrapOutcome out;
        const auto result = CookTextureAssetSetWithOutcome(request, out, error);
        return result == Result::Created || result == Result::Updated || result == Result::NoChange;
    }
} // 名前空間 NorvesLib::Tools::AssetCook
