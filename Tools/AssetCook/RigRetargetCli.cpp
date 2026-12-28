#include "RigRetargetCook.h"
#include "NativeCookArguments.h"
#include "ImportCliOptions.h"
#include "RigSingleCook.h"
#include "SkeletalRoleFileCook.h"
#include "AssetCookOutput.h"
#include "CookManagedTransactionController.h"
#include "TextureAssetSetOutput.h"
#include <cstring>
#include <cstdio>
namespace NorvesLib::Tools::AssetCook::Detail
{
    namespace C = Core::Container;
    namespace
    {
        struct RetargetStage
        {
            std::filesystem::path Path;
            ~RetargetStage()
            {
                if (!Path.empty())
                {
                    std::error_code ec;
                    std::filesystem::remove_all(Path, ec);
                }
            }
        };
    } // namespace
    bool RunRigRetargetCommand(int argc, const char* const* argv, int& exitCode)
    {
        if (argc < 2 || !argv || !argv[1] || std::strcmp(argv[1], "--retarget-clip") != 0)
        {
            return false;
        }
        exitCode = 1;
        const auto reject = [&](const char* reason)
        {
            std::fprintf(stderr, "AssetCook retarget error: %s\n", reason);
            return true;
        };
        try
        {
            C::AnsiString error;
            C::VariableArray<C::AnsiString> args;
            if (!CollectNativeCookArguments(argc, argv, args, error))
            {
                return reject(error.c_str());
            }
            if (args.size() == 3 && args[2] == "--help")
            {
                std::puts(
                    "AssetCook --retarget-clip --input <BVH/glTF/GLB> --skeleton <target glTF/GLB> --role-profile <JSON> --out <new-directory> --logical <animation-path> [--clip <source clip>] [--clip-name <output name>] [--variant <name>] [--retarget-report <path>]");
                std::puts("[--provenance <file>] [--require-provenance] [--strict-provenance]");
                std::puts(
                    "クリップ設定: [--clip-optimize] [--clip-quantize] [--clip-max-vertex-error-m <m>] "
                    "[--clip-max-joint-error-m <m>] [--clip-max-rotation-error-deg <deg>] [--clip-report <path>]");
                std::puts(
                    "共有rootへの増分cookはasset-set v2のskeleton_path / role_profile / source_clipを使ってください。");
                std::puts(
                    "動画由来の補正はrole-profileのprocessingで指定: spike_threshold_degrees / smoothing_radius / "
                    "average_cycles / time_scale / analyze_contacts / generate_foot_markers / desired_ground_speed / "
                    "derive_root_motion。接地の計測結果はpackageと同じ場所の.motion_report.jsonへ出力します。");
                exitCode = 0;
                return true;
            }
            SingleAssetCookRequest request;
            request.Kind = "animation";
            request.Format = "nvskel.v1.clips";
            request.EntryTypeText = "Anm1";
            request.EntryName = "__clips__";
            request.Variant = "default";
            std::filesystem::path destination;
            C::VariableArray<C::AnsiString> seen;
            ProvenanceCliOptions provenance;
            C::VariableArray<const char*> tokens;
            for (const auto& arg : args)
            {
                tokens.push_back(arg.c_str());
            }
            const int count = static_cast<int>(tokens.size());
            for (int i = 2; i < count; ++i)
            {
                const char* argumentError = nullptr;
                const auto parsed = ParseProvenanceArgument(count, tokens.data(), i, provenance, argumentError);
                if (parsed == ImportArgumentResult::Rejected)
                {
                    return reject(argumentError);
                }
                if (parsed == ImportArgumentResult::Accepted)
                {
                    continue;
                }
                const C::AnsiStringView token(args[i]);
                const auto equals = token.find('=');
                const auto key = equals == C::AnsiStringView::npos ? token : token.substr(0, equals);
                for (const auto& old : seen)
                {
                    if (C::AnsiStringView(old) == key)
                    {
                        if (key == C::AnsiStringView("--clip-quantize"))
                        {
                            return reject(reinterpret_cast<const char*>(u8"--clip-quantize は値を取らず、重複して指定できません"));
                        }
                        return reject("duplicate_argument");
                    }
                }
                seen.push_back(C::AnsiString(key));
                const bool clipFlag = key == C::AnsiStringView("--clip-optimize") ||
                                      key == C::AnsiStringView("--clip-quantize");
                const bool clipReport = key == C::AnsiStringView("--clip-report");
                const bool clipValue = clipReport || key == C::AnsiStringView("--clip-max-vertex-error-m") ||
                    key == C::AnsiStringView("--clip-max-joint-error-m") ||
                    key == C::AnsiStringView("--clip-max-rotation-error-deg");
                if (clipFlag || clipValue)
                {
                    const char* raw = equals != C::AnsiStringView::npos ? args[i].c_str() + equals + 1 : nullptr;
                    if (!raw && clipValue && i + 1 < count)
                    {
                        raw = args[++i].c_str();
                    }
                    // 共通解析に指定状態を反映し、パスは UTF-8 から構築する。
                    const bool nativeReport = clipReport && raw && *raw && std::strncmp(raw, "--", 2) != 0;
                    const char* parsedValue = nativeReport ? "." : raw;
                    bool consumed = false;
                    std::string clipError;
                    if (!TryParseClipOptimizeArgument({key.data(), key.size()}, parsedValue, request.ClipOptimize,
                                                      consumed, clipError))
                    {
                        return reject(clipError.c_str());
                    }
                    if (nativeReport)
                    {
                        request.ClipOptimize.ReportPath = std::filesystem::u8path(raw);
                    }
                    continue;
                }
                C::AnsiStringView value;
                if (equals != C::AnsiStringView::npos)
                {
                    value = token.substr(equals + 1);
                }
                else
                {
                    if (++i >= count)
                    {
                        return reject("missing_value");
                    }
                    value = C::AnsiStringView(args[i]);
                }
                if (value.empty() || value.substr(0, 2) == C::AnsiStringView("--"))
                {
                    return reject("missing_value");
                }
                const auto path = [&]() { return std::filesystem::u8path(value.begin(), value.end()); };
                if (key == C::AnsiStringView("--input"))
                {
                    request.InputPath = path();
                }
                else if (key == C::AnsiStringView("--skeleton"))
                {
                    request.RetargetSkeletonPath = path();
                }
                else if (key == C::AnsiStringView("--role-profile"))
                {
                    request.RetargetProfilePath = path();
                }
                else if (key == C::AnsiStringView("--retarget-report"))
                {
                    request.RetargetReportPath = path();
                }
                else if (key == C::AnsiStringView("--out"))
                {
                    destination = path();
                }
                else if (key == C::AnsiStringView("--logical"))
                {
                    request.LogicalPath = C::AnsiString(value);
                }
                else if (key == C::AnsiStringView("--clip"))
                {
                    request.RetargetSourceClip = C::AnsiString(value);
                }
                else if (key == C::AnsiStringView("--clip-name"))
                {
                    request.RetargetClipName = C::AnsiString(value);
                }
                else if (key == C::AnsiStringView("--variant"))
                {
                    request.Variant = C::AnsiString(value);
                }
                else
                {
                    return reject("unknown_argument");
                }
            }
            std::string clipError;
            if (!ValidateClipOptimizeOptions(request.ClipOptimize, clipError))
            {
                return reject(clipError.c_str());
            }
            if (request.InputPath.empty() || request.RetargetSkeletonPath.empty() ||
                request.RetargetProfilePath.empty() || request.LogicalPath.empty() || destination.empty())
            {
                return reject("required_argument");
            }
            auto target = std::filesystem::absolute(destination).lexically_normal();
            while (target != target.root_path() && !target.has_filename())
            {
                target = target.parent_path();
            }
            std::error_code ec;
            if (std::filesystem::exists(target, ec) || ec)
            {
                return reject("output_already_exists_or_inaccessible");
            }
            if (!PrepareSingleCookProvenance(request.InputPath, request.LogicalPath, provenance,
                                             request.Provenance, error))
            {
                return reject(error.c_str());
            }
            // レポートが生成元の記録や公開後の出力先を上書きしないことを確かめる。
            request.ManifestPath = target / "manifest.json";
            request.PackagePath = target / "Cooked/Animations/clip.nvpk";
            const auto& recordFile = request.Provenance;
            CookDependencySnapshot inputs;
            inputs.Files.push_back({recordFile.FilePath, CookDependencyRole::Provenance, recordFile.bFilePresent,
                                    recordFile.FileSize, recordFile.FileHash});
            if (!GuardRetargetReportRequest(request, inputs, error) || !GuardClipReportRequest(request, inputs, error))
            {
                return reject(error.c_str());
            }
            std::filesystem::create_directories(target.parent_path(), ec);
            if (ec)
            {
                return reject("output_parent");
            }
#if !defined(_WIN32)
            return reject("windows_required");
#else
            C::AnsiString token;
            if (!ManagedTransaction::Token(token, error))
            {
                return reject(error.c_str());
            }
            const auto proposed = target.parent_path() / (C::AnsiString(".retarget-stage-") + token).c_str();
            RetargetStage stage;
            if (!std::filesystem::create_directory(proposed, ec) || ec)
            {
                return reject("output_stage");
            }
            stage.Path = proposed;
            request.ManifestPath = stage.Path / "manifest.json";
            request.PackagePath = stage.Path / "Cooked/Animations/clip.nvpk";
            CookPreparedPlan prepared;
            if (!PrepareCookOutputPlan(request, 1, nullptr, prepared, error) || !CookSingleAsset(request, error))
            {
                return reject(error.c_str());
            }
            // 実際に書いたpackage/manifestを既存captureで照合してから、新規directoryだけを公開する。
            C::VariableArray<uint8_t> manifestBytes;
            // 既存codecのエラー引数だけ標準文字列で受ける。所有データは独自型。
            std::string codecError;
            Core::Asset::AssetManifest manifest;
            CookOutputRecord record;
            if (!ReadSkeletalBinaryFile(request.ManifestPath, manifestBytes, codecError) ||
                !manifest.LoadFromJsonText(ToCoreString(
                    C::AnsiStringView(reinterpret_cast<const char*>(manifestBytes.data()), manifestBytes.size()))) ||
                !CaptureCookOutputRecord(prepared.Context, manifest, record, error) ||
                !VerifyCookProvenanceFile(request.Provenance, error) ||
                !PublishNewTextureAssetSet(stage.Path, target, error))
            {
                return reject(error.empty() ? "retarget_publication_failed" : error.c_str());
            }
            stage.Path.clear();
            exitCode = 0;
            std::puts("AssetCook retarget_clip published");
            return true;
#endif
        }
        catch (const std::exception& exception)
        {
            return reject(exception.what());
        }
    }
} // namespace NorvesLib::Tools::AssetCook::Detail
