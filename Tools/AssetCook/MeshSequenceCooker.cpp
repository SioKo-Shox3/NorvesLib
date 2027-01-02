#include "MeshSequenceCooker.h"

#include "Asset/CookedMeshSequenceWriter.h"
#include "FileStream/FileStream.h"
#include "MeshCooker.h"
#include "MeshSequenceSpec.h"
#include "NativeCookPath.h"
#include "Resource/ImportSettingsFile.h"
#include "Resource/ImportSettingsHash.h"
#include "Resource/ImportTransform.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <system_error>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Asset = Core::Asset;
        namespace Format = Asset::CookedMeshSequenceFormatV0;
        namespace Import = Core::AssetImport;
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using MeshSequenceDetail::AppendRanges;
        using MeshSequenceDetail::Decimal;
        using Path = std::filesystem::path;
        using WriteStatus = Asset::CookedMeshSequenceWriteStatus;

        constexpr uint64_t MeshSequenceCookVersion = 1;

        void HashByte(uint64_t& hash, uint8_t value)
        {
            hash = (hash ^ value) * Asset::AssetPackageFormatV1::Fnv1a64Prime;
        }

        void HashInteger(uint64_t& hash, uint64_t value)
        {
            for (size_t i = 0; i < sizeof(value); ++i)
            {
                HashByte(hash, static_cast<uint8_t>(value >> (8 * i)));
            }
        }

        bool FrameError(const MeshSequenceFrameFile& file, AnsiString& error)
        {
            AnsiString name;
            if (file.bEmpty)
            {
                name = "frames.empty";
            }
            else if (!Detail::EncodeCookPathUtf8(file.Path.filename(), name))
            {
                name = "ファイル名を表示できません";
            }
            error = "フレーム " + Decimal(file.Number) + "（" + name + "）: " + error;
            return false;
        }

        bool CheckSettings(const Import::ImportSettings& settings, AnsiString& error)
        {
            if (settings.Repair.bRequested)
            {
                error = "メッシュ列では repair に項目を指定できません。";
            }
            else if (settings.Lod.bRequested)
            {
                error = "メッシュ列では lod に項目を指定できません。";
            }
            else if (settings.Collision.Mode != Import::CollisionImportMode::None)
            {
                error = "メッシュ列の collision.mode には none だけを指定できます。";
            }
            else if (settings.bFlipU || settings.bFlipV)
            {
                error = "メッシュ列には UV がないため、mesh.flipU も mesh.flipV も有効にできません。";
            }
            else if (settings.Origin == Import::OriginMode::SurfaceCentroid)
            {
                error = "列全体で共通の重心が決まらないため、origin.mode に surface_centroid は指定できません。";
            }
            else
            {
                return true;
            }
            return false;
        }

        bool CheckFrameSettings(const Path& path, VariableArray<Path>& inputFiles, AnsiString& error)
        {
            Path settings = path;
            settings += ".import.json";
            std::error_code ec;
            const auto status = std::filesystem::symlink_status(settings, ec);
            if (status.type() == std::filesystem::file_type::not_found &&
                (!ec || (ec.category() == std::system_category() &&
                         Import::IsMissingWindowsSettingsFileError(static_cast<uint32_t>(ec.value())))))
            {
                inputFiles.push_back(std::move(settings));
                return true;
            }
            if (ec || !std::filesystem::status_known(status))
            {
                error = "フレームの隣に .import.json があるか調べられません。";
                return false;
            }
            error = "フレームの隣に .import.json があります。取り込み設定は列の記述の隣の "
                    "<記述ファイル名>.import.json にまとめてください。";
            return false;
        }

        bool ReadFrame(const MeshSequenceFrameFile& file, const MeshSequenceSpec& spec, GltfSequenceFrame& frame,
                       VariableArray<Path>* inputFiles, AnsiString& error)
        {
            if (file.bEmpty)
            {
                return true;
            }
            Core::Container::String path;
            FileStream::FileStream input;
            if (!Core::Gltf::NativeSourcePathToUtf8(file.Path, path) ||
                !input.Open(path, FileStream::FileMode::Read, FileStream::FileAccess::Read))
            {
                error = "入力ファイルを開けません。";
                return false;
            }
            const int64_t size = input.GetSize();
            if (size < 0 || input.Tell() != 0)
            {
                error = "入力ファイルの長さを調べられません。";
                return false;
            }
            if (static_cast<uint64_t>(size) > spec.MaxFrameInputBytes)
            {
                error = "入力ファイルの長さ " + Decimal(size) + " バイトが上限 " +
                        Decimal(spec.MaxFrameInputBytes) + " バイトを超えます。";
                return false;
            }
            VariableArray<uint8_t> source(static_cast<size_t>(size));
            uint8_t extra = 0;
            if ((!source.empty() && input.Read(source.data(), source.size()) != source.size()) ||
                input.Read(&extra, 1) != 0 || !input.IsEOF())
            {
                error = "入力ファイルを先に調べた長さどおりに読み込めません。";
                return false;
            }
            const GltfSequenceFrameOptions options{spec.VelocityAttribute, spec.MaxFrameVertices,
                                                   spec.MaxFrameTriangles, spec.MaxFrameInputBytes};
            if (!ReadGltfSequenceFrame(source, file.Path, options, frame, error))
            {
                return false;
            }
            if (inputFiles)
            {
                VariableArray<Path> external;
                if (!CollectGltfExternalFilePaths(source, file.Path, external, error))
                {
                    return false;
                }
                for (auto& buffer : external)
                {
                    inputFiles->push_back(std::move(buffer));
                }
            }
            return true;
        }

        bool TransformVertices(Span<GltfSequenceVertex> vertices, Span<uint32_t> indices,
                               const Import::ImportSettings& settings, AnsiString& error)
        {
            constexpr Import::ImportVertexLayout Layout{sizeof(GltfSequenceVertex), offsetof(GltfSequenceVertex, Position),
                offsetof(GltfSequenceVertex, Normal), offsetof(GltfSequenceVertex, TexCoord)};
            const auto outcome = Import::ApplyImportTransform(
                {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size_bytes()}, vertices.size(), Layout, indices, settings);
            if (outcome.Result != Import::TransformResult::Success)
            {
                error = "取り込み設定で位置と法線を変換できません。倍率と原点を確認してください。";
                return false;
            }
            return true;
        }

        struct AxisMatrix
        {
            double Rows[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

            double Component(size_t row, const float (&v)[3]) const
            {
                return Rows[row][0] * v[0] + Rows[row][1] * v[1] + Rows[row][2] * v[2];
            }
        };

        bool ReadAxes(Import::ImportSettings settings, AxisMatrix& axes, AnsiString& error)
        {
            settings.Scale = 1.0;
            settings.Fit = Import::FitAxis::None;
            settings.FitMeters = 1.0;
            settings.Origin = Import::OriginMode::Keep;
            std::fill_n(settings.OriginOffset, 3, 0.0);

            // 変換した単位ベクトルが行列の各列になる。法線と頂点番号も変換に必要。
            GltfSequenceVertex basis[3];
            uint32_t indices[] = {0, 1, 2};
            for (size_t i = 0; i < 3; ++i)
            {
                basis[i].Position[i] = 1.0f;
                basis[i].Normal[i] = 1.0f;
            }
            if (!TransformVertices(basis, indices, settings, error))
            {
                return false;
            }
            for (size_t row = 0; row < 3; ++row)
            {
                for (size_t column = 0; column < 3; ++column)
                {
                    axes.Rows[row][column] = basis[column].Position[row];
                }
            }
            return true;
        }

        struct SequenceBounds
        {
            double Minimum[3];
            double Maximum[3];

            SequenceBounds()
            {
                std::fill_n(Minimum, 3, std::numeric_limits<double>::max());
                std::fill_n(Maximum, 3, std::numeric_limits<double>::lowest());
            }

            void Include(const AxisMatrix& axes, const GltfSequenceVertex& vertex)
            {
                for (size_t i = 0; i < 3; ++i)
                {
                    const double value = axes.Component(i, vertex.Position);
                    Minimum[i] = std::min(Minimum[i], value);
                    Maximum[i] = std::max(Maximum[i], value);
                }
            }
        };

        bool ResolveTransform(const SequenceBounds& bounds, Import::ImportSettings& settings, AnsiString& error)
        {
            const auto scale = Import::ResolveUniformImportScale(settings, bounds.Minimum, bounds.Maximum);
            if (scale.Result != Import::TransformResult::Success)
            {
                error = "列全体の範囲から倍率を決められません。units.fit の軸と長さを確認してください。";
                return false;
            }
            settings.Fit = Import::FitAxis::None;
            settings.FitMeters = 1.0;
            settings.Scale = scale.Value;
            const auto origin = settings.Origin;
            if (origin == Import::OriginMode::BoundsCenter || origin == Import::OriginMode::BoundsBottomCenter)
            {
                settings.Origin = Import::OriginMode::Custom;
                for (size_t i = 0; i < 3; ++i)
                {
                    const double pivot = origin == Import::OriginMode::BoundsBottomCenter && i == 1
                        ? bounds.Minimum[i] : bounds.Minimum[i] / 2.0 + bounds.Maximum[i] / 2.0;
                    settings.OriginOffset[i] = -pivot * scale.Value;
                }
            }
            return true;
        }

        struct FrameSummary
        {
            uint64_t Hash;
            uint32_t VertexCount;
            uint32_t TriangleCount;
            bool bHasVelocity;

            explicit FrameSummary(const GltfSequenceFrame& frame)
                : Hash(frame.SourceHash), VertexCount(static_cast<uint32_t>(frame.Vertices.size())),
                  TriangleCount(static_cast<uint32_t>(frame.Indices.size() / 3)), bHasVelocity(frame.bHasVelocity)
            {
            }

            bool operator==(const FrameSummary&) const = default;

            uint64_t OutputBytes() const
            {
                // ヘッダと表の各行は整列済み。本体はフレームごとに末尾の余白も数える。
                const uint64_t size = uint64_t{VertexCount} * Format::VertexStride +
                                      uint64_t{TriangleCount} * Format::TriangleStride;
                constexpr uint64_t Mask = Format::FrameAlignment - 1;
                return Format::FrameRecordSize + ((size + Mask) & ~Mask);
            }
        };

        struct SequencePlan
        {
            VariableArray<FrameSummary> Frames;
            AxisMatrix Axes;
            Import::ImportSettings Settings;
        };

        bool InspectSequence(const MeshSequenceSpec& spec, bool bAutoSettings, SequencePlan& plan,
                             MeshSequenceCookResult& result, AnsiString& error)
        {
            SequenceBounds bounds;
            VariableArray<uint32_t> missingVelocity, missingMesh;
            uint64_t outputBytes = Format::HeaderSize;
            plan.Frames.reserve(spec.Frames.size());
            for (const auto& file : spec.Frames)
            {
                result.InputFiles.push_back(file.Path);
                GltfSequenceFrame frame;
                if ((bAutoSettings && !file.bEmpty && !CheckFrameSettings(file.Path, result.InputFiles, error)) ||
                    !ReadFrame(file, spec, frame, &result.InputFiles, error))
                {
                    return FrameError(file, error);
                }
                const auto& summary = plan.Frames.emplace_back(frame);
                outputBytes += summary.OutputBytes();
                if (outputBytes > spec.MaxOutputBytes)
                {
                    error = "nvvat の合計 " + Decimal(outputBytes) + " バイトが上限 " +
                            Decimal(spec.MaxOutputBytes) + " バイトを超えます。";
                    return FrameError(file, error);
                }
                if (frame.Vertices.empty())
                {
                    ++result.EmptyFrameCount;
                    if (!file.bEmpty)
                    {
                        missingMesh.push_back(file.Number);
                    }
                    continue;
                }
                result.MaxVertexCount = std::max(result.MaxVertexCount, summary.VertexCount);
                result.MaxTriangleCount = std::max(result.MaxTriangleCount, summary.TriangleCount);
                result.bHasVelocity |= summary.bHasVelocity;
                if (!summary.bHasVelocity)
                {
                    missingVelocity.push_back(file.Number);
                }
                for (const auto& vertex : frame.Vertices)
                {
                    bounds.Include(plan.Axes, vertex);
                }
            }

            result.FrameCount = static_cast<uint32_t>(plan.Frames.size());
            if (result.FrameCount == result.EmptyFrameCount)
            {
                error = "すべてのフレームが空です。メッシュを含むフレームが 1 つ以上必要です。";
                return false;
            }
            if (result.bHasImportSettings && !ResolveTransform(bounds, plan.Settings, error))
            {
                return false;
            }
            result.AppliedScale = plan.Settings.Scale;
            if (!result.bHasVelocity)
            {
                result.Warnings.push_back("どのフレームにも属性「" + spec.VelocityAttribute +
                    "」がないため、速さを 0 とし、速さの情報を持たない列にしました。");
            }
            else if (!missingVelocity.empty())
            {
                AppendRanges(result.Warnings.emplace_back(), "速さの属性がなく、速さを 0 としたフレーム", missingVelocity);
            }
            if (!missingMesh.empty())
            {
                AppendRanges(result.Warnings.emplace_back(), "メッシュがなく、空にしたフレーム", missingMesh);
            }
            return true;
        }

        const char* DescribeWriteError(WriteStatus status)
        {
            switch (status)
            {
            case WriteStatus::InvalidFrameRate: return "フレームレートの分子と分母には正の整数が必要です。";
            case WriteStatus::UnknownMaterial: return "材質の種類が不明です。";
            case WriteStatus::TooManyFrames: return "フレーム数が上限を超えています。";
            case WriteStatus::InvalidVertexCount: return "頂点数が不正です。";
            case WriteStatus::InvalidIndexCount: return "三角形の頂点番号の個数が不正です。";
            case WriteStatus::InvalidPosition: return "位置が nvvat で表せる範囲を超えています。";
            case WriteStatus::InvalidVelocity: return "速さが nvvat で表せる範囲を超えています。";
            case WriteStatus::UnexpectedVelocity: return "速さの情報を持たない列に 0 以外の速さがあります。";
            case WriteStatus::InvalidNormal: return "法線を符号化できません。";
            case WriteStatus::IndexOutOfRange: return "三角形の頂点番号が頂点の範囲を超えています。";
            case WriteStatus::EmptySequence: return "すべてのフレームが空です。";
            default: return "メッシュ列を書き出せません。";
            }
        }

        bool AddFrame(GltfSequenceFrame& frame, const SequencePlan& plan, double velocityScale,
                      Asset::CookedMeshSequenceWriter& writer, AnsiString& error)
        {
            VariableArray<Asset::CookedMeshSequenceVertex> vertices(frame.Vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                const auto& source = frame.Vertices[i];
                auto& vertex = vertices[i];
                std::copy_n(source.Position, 3, vertex.Position);
                std::copy_n(source.Normal, 3, vertex.Normal);
                if (!frame.bHasVelocity)
                {
                    continue; // 速さは初期値の 0 のままにする。
                }
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    // 速さには原点の移動を加えず、すべての倍率を掛けた後にだけ丸める。
                    const double value = plan.Axes.Component(axis, source.Velocity) * plan.Settings.Scale * velocityScale;
                    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                    {
                        error = "頂点 " + Decimal(i) + " の変換後の速さを有限の float で表せません。";
                        return false;
                    }
                    vertex.Velocity[axis] = static_cast<float>(value);
                }
            }
            // 書き出し用の頂点に移したら、量子化の領域を確保する前に元の頂点を解放する。
            VariableArray<GltfSequenceVertex>{}.swap(frame.Vertices);
            const auto added = writer.AddFrame(vertices, frame.Indices);
            if (!added.Succeeded())
            {
                error = DescribeWriteError(added.Status);
                error += "（Element = " + Decimal(added.Element) + "）";
                return false;
            }
            return true;
        }

        bool WriteSequence(const MeshSequenceSpec& spec, const SequencePlan& plan,
                           MeshSequenceCookResult& result, AnsiString& error)
        {
            Asset::CookedMeshSequenceWriter writer({spec.FpsNumerator, spec.FpsDenominator,
                                                    spec.Material, result.bHasVelocity});
            for (size_t i = 0; i < spec.Frames.size(); ++i)
            {
                const auto& file = spec.Frames[i];
                GltfSequenceFrame frame;
                if (!ReadFrame(file, spec, frame, nullptr, error))
                {
                    error = "再読み込みに失敗しました。調べている間に内容が変わった可能性があります。" + error;
                    return FrameError(file, error);
                }
                if (FrameSummary(frame) != plan.Frames[i])
                {
                    error = "調べている間に内容が変わったため、書き出しを中止しました。";
                    return FrameError(file, error);
                }
                // 読み取り時に時計回りになっている。ここでの表裏の変更は取り込み設定に従う。
                if (result.bHasImportSettings && !frame.Vertices.empty() &&
                    !TransformVertices(frame.Vertices, frame.Indices, plan.Settings, error))
                {
                    return FrameError(file, error);
                }
                if (!AddFrame(frame, plan, spec.VelocityScale, writer, error))
                {
                    return FrameError(file, error);
                }
            }
            const auto status = writer.Finish(result.Bytes);
            if (status != WriteStatus::Success)
            {
                error = DescribeWriteError(status);
                return false;
            }
            return true;
        }

        bool ComputeSourceHash(const MeshSequenceSpec& spec, const SequencePlan& plan,
                               const Import::LoadedImportSettings& loaded, uint64_t& out, AnsiString& error)
        {
            uint64_t hash = Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis;
            HashInteger(hash, MeshSequenceCookVersion);
            HashInteger(hash, spec.SourceBytes.size());
            for (uint8_t byte : spec.SourceBytes)
            {
                HashByte(hash, byte);
            }
            for (size_t i = 0; i < plan.Frames.size(); ++i)
            {
                HashInteger(hash, spec.Frames[i].Number);
                HashByte(hash, plan.Frames[i].VertexCount == 0 ? 1 : 0);
                HashInteger(hash, plan.Frames[i].Hash);
            }
            // 倍率と原点を固定する前の設定を使う。
            const auto combined = Import::AppendImportSettingsHash(hash, loaded.bPresent, loaded.Settings);
            if (!combined.bValid)
            {
                error = "取り込み設定のハッシュを計算できません。";
                return false;
            }
            out = combined.Value;
            return true;
        }
    } // namespace

    bool CookMeshSequenceSpecFile(const Path& specPath, const Import::ImportSettingsFileOptions& importOptions,
                                  MeshSequenceCookResult& out, AnsiString& error)
    {
        MeshSequenceSpec spec;
        if (!LoadMeshSequenceSpec(specPath, spec, error))
        {
            return false;
        }
        Import::LoadedImportSettings loaded;
        const auto outcome = Import::LoadImportSettingsFile(specPath, importOptions, loaded);
        if (outcome.Result != Import::SettingsFileResult::Success)
        {
            error = "取り込み設定を読み込めません。" + Import::DescribeSettingsFileOutcome(outcome);
            return false;
        }

        MeshSequenceCookResult result;
        SequencePlan plan;
        result.InputFiles.push_back(specPath);
        if (loaded.bPresent)
        {
            if (!CheckSettings(loaded.Settings, error) || !ReadAxes(loaded.Settings, plan.Axes, error))
            {
                return false;
            }
            plan.Settings = loaded.Settings;
            result.bHasImportSettings = true;
            result.ImportSettingsPath = loaded.Path;
        }

        const bool bAutoSettings = !importOptions.bDisabled && importOptions.OverridePath.empty();
        if (loaded.bPresent || bAutoSettings)
        {
            result.InputFiles.push_back(loaded.Path);
        }
        if (!InspectSequence(spec, bAutoSettings, plan, result, error) ||
            !ComputeSourceHash(spec, plan, loaded, result.SourceHash, error) ||
            !WriteSequence(spec, plan, result, error))
        {
            return false;
        }
        out = std::move(result);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
