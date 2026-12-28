#include "RigSplitFileCook.h"
#include "MeshCooker.h"
#include "NativeCookArguments.h"
#include "SkeletalCliOptions.h"
#include <charconv>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <cmath>
namespace NorvesLib::Tools::AssetCook
{
    namespace C = Core::Container;
    namespace S = Core::Skeletal;
    namespace I = Core::AssetImport;
    bool RunRigSplitFileCommand(int argc, const char* const* argv, int& exitCode)
    {
        // 先頭の明示modeだけを扱い、旧modeの値に同じ文字列が含まれても奪わない。
        if (argc < 2 || !argv || !argv[1] || std::strcmp(argv[1], "--rig-split") != 0)
        {
            return false;
        }
        exitCode = 1;
        C::AnsiString error;
        try
        {
            C::VariableArray<C::AnsiString> tokens;
            if (!Detail::CollectNativeCookArguments(argc, argv, tokens, error) || tokens.size() < 2 ||
                tokens[1] != "--rig-split")
            {
                throw std::runtime_error("rig_split: native argument mismatch");
            }
            if (tokens.size() == 3 && tokens[2] == "--help")
            {
                std::cout << "AssetCook --rig-split --input <GLB/glTF> --out <new-directory> --logical <stem>\n"
                             "  --variant <name> --root-joint <name> --loop auto|true|false --no-analysis\n"
                             "  --authored-fps <fps> --source-fps <fps> --time-scale <factor>\n"
                             "  --import-settings <file> --no-sidecar --require-sidecar\n"
                             "  [--provenance <file>] [--require-provenance] [--strict-provenance]\n"
                             "  --clip-optimize: クリップのキーを誤差の上限つきで削減\n"
                             "  --clip-quantize: クリップのキーを量子化して CMPR で書く（minor 1）\n"
                             "  --clip-max-vertex-error-m <m> --clip-max-joint-error-m <m>\n"
                             "  --clip-max-rotation-error-deg <deg> --clip-report <path>\n"
                             "  --skin-influences / --cubicspline / --morph: existing skeletal import options\n";
                exitCode = 0;
                return true;
            }
            C::VariableArray<const char*> args;
            for (const auto& token : tokens)
            {
                args.push_back(token.c_str());
            }
            RigSplitCookRequest request;
            request.Profile = S::RigImportProfile::StaticRootFrame256;
            request.Limits.MaxJoints = 256;
            request.bAnalyzeClips = true;
            SkeletalCliOptions skeletal;
            ProvenanceCliOptions provenance;
            std::filesystem::path destination;
            C::AnsiString logical;
            C::VariableArray<C::AnsiString> seen;
            bool bAnalysisOption = false;
            const auto parseClipOptimize = [&](C::AnsiStringView key, const char* value)
            {
                bool consumed = false;
                std::string parseError;
                if (!TryParseClipOptimizeArgument(std::string_view(key.data(), key.size()), value,
                                                  request.ClipOptimize, consumed, parseError))
                {
                    throw std::runtime_error(parseError);
                }
                return consumed;
            };
            for (int i = 2; i < int(tokens.size()); ++i)
            {
                const char* argumentError = nullptr;
                auto parsed = ParseProvenanceArgument(int(args.size()), args.data(), i, provenance, argumentError);
                if (parsed == ImportArgumentResult::Unhandled)
                {
                    parsed = ParseSkeletalArgument(int(args.size()), args.data(), i, skeletal, argumentError);
                }
                if (parsed == ImportArgumentResult::Rejected)
                {
                    throw std::runtime_error(argumentError);
                }
                if (parsed == ImportArgumentResult::Accepted)
                {
                    continue;
                }
                C::AnsiStringView token(tokens[size_t(i)].data(), tokens[size_t(i)].size());
                const auto equals = token.find('=');
                const auto key = equals == C::AnsiStringView::npos ? token : token.substr(0, equals);
                for (const auto& old : seen)
                {
                    if (C::AnsiStringView(old.data(), old.size()) == key)
                    {
                        throw std::runtime_error("rig_split: duplicate argument");
                    }
                }
                seen.push_back(C::AnsiString(key));
                if (key == C::AnsiStringView("--clip-optimize") ||
                    key == C::AnsiStringView("--clip-quantize"))
                {
                    parseClipOptimize(key, equals == C::AnsiStringView::npos ? nullptr : token.data() + equals + 1);
                    continue;
                }
                const bool flag = key == C::AnsiStringView("--no-analysis") ||
                                  key == C::AnsiStringView("--no-sidecar") ||
                                  key == C::AnsiStringView("--require-sidecar");
                if (flag)
                {
                    if (equals != C::AnsiStringView::npos)
                    {
                        throw std::runtime_error("rig_split: flag has a value");
                    }
                    if (key == C::AnsiStringView("--no-analysis"))
                    {
                        request.bAnalyzeClips = false;
                        request.ClipExplicitKeys |= I::ClipKeyAnalysis;
                    }
                    if (key == C::AnsiStringView("--no-sidecar"))
                    {
                        request.ImportOptions.bDisabled = true;
                    }
                    if (key == C::AnsiStringView("--require-sidecar"))
                    {
                        request.ImportOptions.bRequired = true;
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
                    if (++i >= int(tokens.size()))
                    {
                        throw std::runtime_error("rig_split: missing argument value");
                    }
                    value = C::AnsiStringView(tokens[size_t(i)].data(), tokens[size_t(i)].size());
                }
                if (value.empty() || value.substr(0, 2) == C::AnsiStringView("--"))
                {
                    throw std::runtime_error("rig_split: empty argument value");
                }
                if (parseClipOptimize(key, value.data()))
                {
                    continue;
                }
                const auto path = [&]() { return std::filesystem::u8path(value.begin(), value.end()); };
                const auto number = [&]()
                {
                    double n = 0;
                    const auto r = std::from_chars(value.data(), value.data() + value.size(), n);
                    if (r.ec != std::errc{} || r.ptr != value.data() + value.size() || !std::isfinite(n) || n <= 0)
                    {
                        throw std::runtime_error("rig_split: expected a positive finite number");
                    }
                    return n;
                };
                if (key == C::AnsiStringView("--input"))
                {
                    request.SourcePath = path();
                }
                else if (key == C::AnsiStringView("--out"))
                {
                    destination = path();
                }
                else if (key == C::AnsiStringView("--logical"))
                {
                    logical = C::AnsiString(value);
                }
                else if (key == C::AnsiStringView("--variant"))
                {
                    request.Variant = C::AnsiString(value);
                }
                else if (key == C::AnsiStringView("--import-settings"))
                {
                    request.ImportOptions.OverridePath = path();
                }
                else if (key == C::AnsiStringView("--root-joint"))
                {
                    request.ClipRootJoint = C::AnsiString(value);
                    request.ClipExplicitKeys |= I::ClipKeyRootJoint;
                    bAnalysisOption = true;
                }
                else if (key == C::AnsiStringView("--loop"))
                {
                    request.ClipExplicitKeys |= I::ClipKeyLoop;
                    bAnalysisOption = true;
                    if (value == C::AnsiStringView("auto"))
                    {
                        request.ClipAnalysis.Loop = S::RigClipLoopMode::Auto;
                    }
                    else if (value == C::AnsiStringView("true"))
                    {
                        request.ClipAnalysis.Loop = S::RigClipLoopMode::Loop;
                    }
                    else if (value == C::AnsiStringView("false"))
                    {
                        request.ClipAnalysis.Loop = S::RigClipLoopMode::Once;
                    }
                    else
                    {
                        throw std::runtime_error("rig_split: invalid loop mode");
                    }
                }
                else if (key == C::AnsiStringView("--time-scale"))
                {
                    request.ClipAnalysis.TimeScale = number();
                    request.ClipExplicitKeys |= I::ClipKeyTimeScale;
                    bAnalysisOption = true;
                }
                else if (key == C::AnsiStringView("--source-fps"))
                {
                    request.ClipAnalysis.SourceFps = number();
                    request.ClipExplicitKeys |= I::ClipKeySourceFps;
                    bAnalysisOption = true;
                }
                else if (key == C::AnsiStringView("--authored-fps"))
                {
                    request.ClipAnalysis.AuthoredFps = number();
                    request.ClipExplicitKeys |= I::ClipKeyAuthoredFps;
                    bAnalysisOption = true;
                }
                else
                {
                    throw std::runtime_error("rig_split: unknown or mixed-mode argument");
                }
            }
            const char* skeletalError = nullptr;
            if (!ValidateSkeletalArguments(skeletal, true, skeletalError))
            {
                throw std::runtime_error(skeletalError);
            }
            std::string clipOptimizeError;
            if (!ValidateClipOptimizeOptions(request.ClipOptimize, clipOptimizeError))
            {
                throw std::runtime_error(clipOptimizeError);
            }
            request.DecodeOptions = skeletal.Decode;
            if (request.SourcePath.empty() || destination.empty() || logical.empty() ||
                (!request.bAnalyzeClips && bAnalysisOption) ||
                (request.ImportOptions.bDisabled &&
                 (request.ImportOptions.bRequired || !request.ImportOptions.OverridePath.empty())) ||
                ((request.ClipAnalysis.AuthoredFps == 0) != (request.ClipAnalysis.SourceFps == 0)))
            {
                throw std::runtime_error("rig_split: missing input/output/logical or conflicting settings");
            }
            request.SkeletonPath = logical + ".skeleton";
            request.MeshPath = logical + ".skinmesh";
            request.BankPath = logical + ".clips";
            if (RejectFbxModelSourceFile(request.SourcePath, error) ||
                !PrepareSingleCookProvenance(request.SourcePath, logical, provenance, request.Provenance, error))
            {
                throw std::runtime_error(error.c_str());
            }
            RigSplitFileCookResult result;
            if (!CookRigSplitFile(request, destination, result, error))
            {
                throw std::runtime_error(error.c_str());
            }
            std::cout << "RIG_SPLIT_COOK result=pass joints=" << result.JointCount << " clips=" << result.ClipCount
                      << " textures=" << result.TextureCount << " source_hash=" << result.SourceHash << "\n";
            exitCode = 0;
        }
        catch (const std::exception& ex)
        {
            std::cerr << "AssetCook error: " << ex.what() << "\n";
        }
        catch (...)
        {
            std::cerr << "AssetCook error: rig_split execution_exception\n";
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
