// 地形の層の登録、参照入力の記録、段ごとの計算と出力の収集。
#include "TerrainLayerRegistry.h"

#include "TerrainSpecInput.h"
#include "Asset/AssetManifest.h"

#include <new>
#include <stdexcept>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Asset::CookedTexturePixelFormat;
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;

    namespace
    {
        // 層自身が返した失敗にも、層の処理中のメモリ不足にも名前を付ける。
        template <typename Operation>
        bool RunLayerOperation(const char* name, AnsiString& error, Operation&& operation)
        {
            try
            {
                if (operation())
                {
                    return true;
                }
            }
            catch (const std::bad_alloc&)
            {
                error = "処理に必要なメモリを確保できません。";
            }
            catch (const std::length_error&)
            {
                error = "配列または文字列が格納上限を超えました。";
            }
            error = AnsiString("地形の層「") + name + "」で失敗しました。" + error;
            return false;
        }
    } // namespace

    TerrainLayerInputReader::TerrainLayerInputReader(uint64_t& sourceHash, VariableArray<std::filesystem::path>& inputFiles) noexcept
        : m_SourceHash(sourceHash), m_InputFiles(inputFiles)
    {
    }

    bool TerrainLayerInputReader::Read(const std::filesystem::path& path, VariableArray<uint8_t>& bytes, AnsiString& error)
    try
    {
        if (!TerrainSpecInput::ReadBinary(path, bytes, error))
        {
            error = TerrainSpecInput::DescribePath(path) + " を読み取れません。" + error;
            return false;
        }
        // 一覧への追加が失敗した場合は、ハッシュにも含めない。
        m_InputFiles.push_back(path);
        TerrainSpecInput::HashFile(m_SourceHash, bytes);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "地形の入力を読むメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "地形の入力が格納上限を超えました。";
        return false;
    }

    bool AppendTerrainLayerRegistrations(TerrainLayerRegistrations& out, AnsiString& error)
    try
    {
        // ここでの登録順が NVTRN 内の層の並びになる。新しい層は末尾に追加する。
        // 静的ライブラリからも各層がリンクされるよう、各 .cpp で定義した定数を直接参照する。
        extern const TerrainLayerRegistration TerrainNormalLayerRegistration;
        extern const TerrainLayerRegistration TerrainRecipeLayerRegistration;
        extern const TerrainLayerRegistration TerrainEnvironmentLayerRegistration;
        extern const TerrainLayerRegistration TerrainProtectionLayerRegistration;
        extern const TerrainLayerRegistration TerrainHoleLayerRegistration;
        out.push_back(&TerrainNormalLayerRegistration);
        out.push_back(&TerrainRecipeLayerRegistration);
        out.push_back(&TerrainEnvironmentLayerRegistration);
        out.push_back(&TerrainProtectionLayerRegistration);
        out.push_back(&TerrainHoleLayerRegistration);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "地形の層を登録するメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "地形の層の登録数が上限を超えました。";
        return false;
    }

    bool CreateTerrainLayers(Span<const TerrainLayerRegistration* const> registrations, const Core::JsonValue& root,
                             const std::filesystem::path& specPath, double cellSizeM, uint32_t tileCells,
                             VariableArray<TerrainLayerInstance>& out, AnsiString& error)
    {
        if (!root.IsObject())
        {
            error = "地形の記述のルートにはオブジェクトを指定してください。";
            return false;
        }
        VariableArray<TerrainLayerInstance> instances;
        for (const auto* registration : registrations)
        {
            if (!registration || !registration->Name || !*registration->Name)
            {
                error = "地形の層に登録名がありません。";
                return false;
            }
            const auto create = [&]()
            {
                if (!registration->Create || registration->Stage >= TerrainLayerStage::Count)
                {
                    error = "生成関数または計算の段が無効です。";
                    return false;
                }
                const char* key = registration->SpecKey;
                const Core::JsonValue section = key ? root.FindMember(key) : Core::JsonValue{};
                if (key && !section.IsValid())
                {
                    return true;
                }
                auto layer = registration->Create();
                if (!Core::Container::IsValid(layer))
                {
                    error = "層を生成できません。";
                    return false;
                }
                const TerrainLayerSpecContext context{specPath, key, cellSizeM, tileCells};
                if (!layer->ParseSpec(context, section, error))
                {
                    return false;
                }
                instances.push_back({registration, std::move(layer)});
                return true;
            };
            if (!RunLayerOperation(registration->Name, error, create))
            {
                return false;
            }
        }
        out = std::move(instances);
        return true;
    }

    bool RunTerrainLayerStages(Span<const TerrainLayerInstance> layers,
                               TerrainLayerComputeContext& context, AnsiString& error)
    {
        // 層の配列は並べ替えない。同じ段の計算と、後の出力の収集に登録順を使う。
        for (uint8_t i = static_cast<uint8_t>(TerrainLayerStage::Shape); i < static_cast<uint8_t>(TerrainLayerStage::Count); ++i)
        {
            const auto stage = static_cast<TerrainLayerStage>(i);
            if (!context.Grid.BeginStage(stage, error))
            {
                return false;
            }
            for (const auto& instance : layers)
            {
                if (instance.Registration->Stage != stage)
                {
                    continue;
                }
                const auto compute = [&]()
                {
                    return instance.Layer->Compute(context, error);
                };
                if (!RunLayerOperation(instance.Registration->Name, error, compute))
                {
                    return false;
                }
            }
        }
        return true;
    }

    bool CollectTerrainLayerOutputs(Span<const TerrainLayerInstance> layers, VariableArray<TerrainLayerOutputBinding>& out,
                                    AnsiString& error)
    {
        VariableArray<TerrainLayerOutputBinding> bindings;
        for (const auto& instance : layers)
        {
            const auto collect = [&]()
            {
                VariableArray<TerrainLayerOutput> outputs;
                instance.Layer->GetOutputs(outputs);
                for (size_t index = 0; index < outputs.size(); ++index)
                {
                    const auto format = outputs[index].PixelFormat;
                    if (format != CookedTexturePixelFormat::R8UNorm && format != CookedTexturePixelFormat::RG8UNorm &&
                        format != CookedTexturePixelFormat::RGBA8UNorm && format != CookedTexturePixelFormat::R16UNorm)
                    {
                        error = AnsiString("FourCC「") + Core::Asset::FormatAssetPackageFourCCText(outputs[index].FourCC) +
                                "」の画素形式は R8・RG8・RGBA8・R16 の UNorm にしてください。";
                        return false;
                    }
                    bindings.push_back({instance.Layer.get(), index, std::move(outputs[index]), instance.Registration->Name});
                }
                return true;
            };
            if (!RunLayerOperation(instance.Registration->Name, error, collect))
            {
                return false;
            }
        }
        out = std::move(bindings);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
