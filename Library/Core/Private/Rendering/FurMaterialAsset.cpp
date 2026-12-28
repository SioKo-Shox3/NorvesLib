// ファー材質を論理パスから読み、参照先のテクスチャがそろった時点で描画用の材質に反映する。
#include "Rendering/FurMaterialAsset.h"

#include "Asset/AssetSystem.h"
#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"
#include "RHI/FormatInfo.h"
#include "RHI/ITexture.h"
#include "Rendering/RenderResources.h"
#include "Rendering/TextureAssetLoader.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Asset/FurMaterialJson.h"
#include "Engine/NorvesEngine.h"
#include "Platform/PlatformFile.h"
#endif

#include <exception>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using Slot = Asset::FurMaterialTextureSlot;
        using State = FurMaterialAssetState;

        constexpr const char* SrgbMapError = "このマップは sRGB なので使えません。線形の形式で焼き直してください。";
        constexpr const char* SlotNames[] = {"albedo", "normal", "length", "flow", "densityClump", "region"};
        static_assert(sizeof(SlotNames) / sizeof(SlotNames[0]) == Asset::FurMaterialTextureSlotCount);

        Container::TSharedPtr<const FurRegionMap> ReadRegionMap(TextureResources& textures,
                                                               const Container::AnsiString& logicalPath,
                                                               const RHI::ITexture& gpu)
        {
            const auto format = gpu.GetFormat();
            const uint32_t width = gpu.GetWidth();
            const uint32_t height = gpu.GetHeight();
            if (width == 0 || height == 0 || gpu.GetArraySize() != 1 ||
                (format != RHI::Format::R8_UNORM && format != RHI::Format::R8G8_UNORM &&
                 format != RHI::Format::R8G8B8A8_UNORM))
            {
                return {};
            }

            // テクスチャの要求と同じ目録と、元画像に戻す条件を使う。
            const auto prepared = textures.PrepareTextureAssetForWorker("Assets/" + logicalPath, {}, "main_render");
            Container::Span<const uint8_t> pixels;
            bool bUseLoose = prepared.ShouldUseLooseFallback();
            if (prepared.HasCookedPayload())
            {
                const auto& cooked = prepared.Payload->Texture;
                using Pixel = Asset::CookedTexturePixelFormat;
                const bool bMatchesFormat =
                    (format == RHI::Format::R8_UNORM && cooked.PixelFormat == Pixel::R8UNorm) ||
                    (format == RHI::Format::R8G8_UNORM && cooked.PixelFormat == Pixel::RG8UNorm) ||
                    (format == RHI::Format::R8G8B8A8_UNORM && cooked.PixelFormat == Pixel::RGBA8UNorm);
                // 焼いた画像の転送に失敗して元画像からミップを作ると、GPU の画像に転送元の指定が付く。
                const bool bGeneratedMips = (gpu.GetUsage() & RHI::ResourceUsage::TransferSrc) != RHI::ResourceUsage::None;
                if (bMatchesFormat && !bGeneratedMips && cooked.LayerCount == 1 &&
                    cooked.Width == width && cooked.Height == height)
                {
                    pixels = cooked.GetMipBytes(0);
                }
                else
                {
                    bUseLoose = prepared.FallbackMode == TextureAssetFallbackMode::DebugAllowLooseFallback &&
                                (bGeneratedMips || (width == 1 && height == 1));
                }
            }

            TextureAssetLooseDecodeResult decoded;
            if (bUseLoose && format == RHI::Format::R8G8B8A8_UNORM)
            {
                decoded = TextureAssetLoader::DecodeLooseFallbackForMainRender(
                    prepared.RequestPath, prepared.LogicalPath, prepared.ResolvedFallbackPath);
                if (!decoded.bSuccess || decoded.CreateInfo.Width != width || decoded.CreateInfo.Height != height)
                {
                    return {};
                }
                pixels = decoded.PixelData;
            }

            const size_t stride = RHI::GetFormatInfo(format).BlockBytes;
            const uint64_t count = static_cast<uint64_t>(width) * height;
            if (pixels.size() % stride != 0 || pixels.size() / stride != count ||
                !textures.IsPreparedTextureAssetCurrent(prepared))
            {
                return {};
            }

            auto map = Container::MakeShared<FurRegionMap>();
            map->Width = width;
            map->Height = height;
            map->RegionIds.resize(static_cast<size_t>(count));
            for (size_t i = 0; i < map->RegionIds.size(); ++i)
            {
                map->RegionIds[i] = pixels[i * stride];
            }
            return map;
        }
    }

    struct FurMaterialAsset::SharedState
    {
        RenderResources* Resources = nullptr;
        Container::TSharedPtr<const Asset::AssetSystem> Assets;
        Container::AnsiString LogicalPath;
        Container::AnsiString Error;
        State Status = State::Empty;
        Asset::FurMaterialDesc Desc;
        MaterialHandle Material;
        // キャッシュが所有し、共有する利用者の数を管理していないので、ここでは解放しない。
        TextureHandle Textures[Asset::FurMaterialTextureSlotCount];
        Container::TSharedPtr<const FurRegionMap> FurRegionTexels;
        bool bNormalTwoChannel = false;
        uint32_t Pending = 0;
        uint64_t CancelSerial = 0;

        bool Fail(Container::AnsiString reason)
        {
            Error = std::move(reason);
            Status = State::Failed;
            return false;
        }

        bool ReadMaterial()
        {
            if (!Assets)
            {
                return Fail("材質の読み込みに使う資産システムがありません。");
            }
#if NORVES_BUILD_DEVELOPMENT
            constexpr auto fallbackMode = Asset::AssetFallbackMode::DebugAllowLooseFallback;
#else
            constexpr auto fallbackMode = Asset::AssetFallbackMode::FailOnCookedFailure;
            // 目録に登録がないと ResolveAsset は設定によらず元ファイルを開くので、先に確認する。
            if (!Assets->FindCookedVariant(LogicalPath, Asset::AssetKind::Material).ShouldUseCooked())
            {
                return Fail("開発ビルド以外では焼いたファー材質が必要です。");
            }
#endif
            const auto resolved = Assets->ResolveAsset(LogicalPath, Asset::AssetKind::Material,
                                                       Asset::AssetManifest::DefaultVariant, fallbackMode);
            if (!resolved.Succeeded())
            {
                return Fail("ファー材質を読み込めませんでした（" + LogicalPath + "）。");
            }
            LogicalPath = resolved.NormalizedLogicalPath;
            if (resolved.UsedCooked())
            {
                auto parsed = Asset::ParseCookedFurMaterial(resolved.Blob);
                if (!parsed.Succeeded())
                {
                    return Fail(Container::AnsiString("焼いたファー材質を解析できませんでした（") +
                                Asset::GetCookedFurMaterialParseStatusName(parsed.Status) + "）。");
                }
                Desc = std::move(parsed.Material);
                return true;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (resolved.RequiresExplicitLog())
            {
                NORVES_LOG_WARNING("FurMaterialAsset", "焼いた材質を読めないため元の JSON を読みます。path=%s",
                                   LogicalPath.c_str());
            }
            if (!Asset::ParseFurMaterialJson(resolved.Blob.GetSpan(), Desc, Error))
            {
                Status = State::Failed;
                return false;
            }
            return true;
#else
            return Fail("開発ビルド以外では元の JSON からファー材質を読み込めません。");
#endif
        }

        MaterialCreateData MakeMaterial(const Asset::FurMaterialDesc& values) const
        {
            const auto texture = [&](Slot slot)
            {
                return Textures[static_cast<uint32_t>(slot)];
            };

            MaterialCreateData data;
            data.DebugName = LogicalPath;
            data.Shading = ShadingModel::Fur;
            data.Fur.Params = values.Params;
            data.Fur.RegionCount = values.RegionCount;
            for (uint32_t i = 0; i < values.RegionCount; ++i)
            {
                data.Fur.Regions[i] = values.Regions[i];
            }
            data.Fur.Maps.Length = texture(Slot::Length);
            data.Fur.Maps.Flow = texture(Slot::Flow);
            data.Fur.Maps.DensityClump = texture(Slot::DensityClump);
            data.Fur.Maps.Region = texture(Slot::Region);
            data.FurRegionTexels = FurRegionTexels;
            data.AlbedoTexture = texture(Slot::Albedo);
            data.NormalTexture = texture(Slot::Normal);
            data.bNormalTwoChannel = bNormalTwoChannel;
            return data;
        }

        void FinishMaterial()
        {
            auto& materials = Resources->Materials();
            const auto data = MakeMaterial(Desc);
            // 資源の一括消去で登録が消えていたら、再読み込み時に作り直す。
            if (Material.IsValid() && materials.GetData(Material))
            {
                if (!materials.Update(Material, data))
                {
                    Fail("ファー材質を更新できませんでした。");
                    return;
                }
            }
            else
            {
                Material = materials.Create(data);
                if (!Material.IsValid())
                {
                    Fail("ファー材質を作成できませんでした。");
                    return;
                }
            }
            Status = State::Ready;
        }

        void CheckCancellation()
        {
            if (Status == State::Loading && Resources->Textures().GetAsyncTextureCancelSerial() != CancelSerial)
            {
                Fail("ファー材質のテクスチャの読み込みが取り消されました。");
            }
        }

        void FailTexture(uint32_t index, const char* reason)
        {
            Fail(Container::AnsiString(reason) + "slot=" + SlotNames[index] + " path=" + Desc.Textures[index].LogicalPath);
            NORVES_LOG_WARNING("FurMaterialAsset", "%s", Error.c_str());
        }

        void FinishTexture(uint32_t index, TextureHandle handle)
        {
            CheckCancellation();
            if (Status != State::Loading)
            {
                return;
            }
            const auto* texture = handle.IsValid() ? Resources->Textures().GetRHITexture(handle) : nullptr;
            if (!texture)
            {
                FailTexture(index, "参照先のマップを読み込めなかったため、ファー材質の読み込みに失敗しました。");
                return;
            }
            const auto slot = static_cast<Slot>(index);
            const auto format = texture->GetFormat();
            if (slot != Slot::Albedo && RHI::GetFormatInfo(format).bSrgb)
            {
                FailTexture(index, SrgbMapError);
                return;
            }
            if (slot == Slot::Normal)
            {
                bNormalTwoChannel = format == RHI::Format::BC5_UNORM;
            }
            else if (slot == Slot::Region)
            {
                const auto& path = Desc.Textures[index].LogicalPath;
                try
                {
                    FurRegionTexels = ReadRegionMap(Resources->Textures(), path, *texture);
                }
                catch (const std::exception&)
                {
                    FurRegionTexels.reset();
                }
                if (!FurRegionTexels)
                {
                    NORVES_LOG_WARNING("FurMaterialAsset", "領域マップを CPU に写せないため、濡れやすさには領域 0 を使います。path=%s",
                                       path.c_str());
                }
            }
            Textures[index] = handle;
            if (--Pending == 0)
            {
                FinishMaterial();
            }
        }
    };

    FurMaterialAsset::FurMaterialAsset()
        : m_State(Container::MakeShared<SharedState>())
    {
    }

    FurMaterialAsset::~FurMaterialAsset()
    {
        Reset();
    }

    bool FurMaterialAsset::Load(RenderResources& resources, const Container::TSharedPtr<const Asset::AssetSystem>& assets,
                                Container::AnsiStringView logicalPath)
    {
        // GetLogicalPath() をそのまま渡した再読み込みでも、前の状態を手放す前にパスを写す。
        auto state = Container::MakeShared<SharedState>();
        state->LogicalPath = Container::AnsiString(logicalPath);
        state->Resources = &resources;
        state->Assets = assets;
        if (m_State->Resources == &resources)
        {
            state->Material = m_State->Material;
        }
        else if (m_State->Resources)
        {
            Reset();
        }
        m_State = state;
        auto& textures = resources.Textures();
        state->CancelSerial = textures.GetAsyncTextureCancelSerial();
        state->Status = State::Loading;
        if (!state->ReadMaterial() || GetState() == State::Failed)
        {
            return false;
        }

        // キャッシュにあると要求中に完了するので、先に全参照を数える。
        for (uint32_t i = 0; i < Asset::FurMaterialTextureSlotCount; ++i)
        {
            const auto& ref = state->Desc.Textures[i];
            if (ref.LogicalPath.empty())
            {
                continue;
            }
            ++state->Pending;

            const bool requiresLinear = static_cast<Slot>(i) != Slot::Albedo;
            const bool checkHash = NORVES_ENABLE_LOGGING && ref.CookedHash != 0;
            if (!requiresLinear && !checkHash)
            {
                continue;
            }
            // 資産システムの設定で sRGB を UNORM として読むと、実際の形式では見分けられない。
            // ミップは線形光で平均済みで値がずれるので、登録の形式でも調べる。
            const auto entry = assets->FindCookedVariant(ref.LogicalPath, Asset::AssetKind::Texture);
            constexpr Container::AnsiStringView srgbSuffix = ".srgb";
            const Container::AnsiStringView format = entry.Reference.Format;
            if (requiresLinear && entry.ShouldUseCooked() && format.size() >= srgbSuffix.size() &&
                format.substr(format.size() - srgbSuffix.size()) == srgbSuffix)
            {
                state->FailTexture(i, SrgbMapError);
                return false;
            }
            if (checkHash && (!entry.ShouldUseCooked() || entry.Reference.CookedHash != ref.CookedHash))
            {
                NORVES_LOG_WARNING("FurMaterialAsset", "参照先とハッシュが一致しません。材質を焼き直す必要があります。"
                                   "material=%s slot=%s path=%s", state->LogicalPath.c_str(), SlotNames[i], ref.LogicalPath.c_str());
            }
        }
        if (state->Pending == 0)
        {
            state->FinishMaterial();
        }

        // 読み込みごとに状態を分け、次の Load や破棄で古いコールバックの参照を失効させる。
        const Container::TWeakPtr<SharedState> weakState = state;
        for (uint32_t i = 0; i < Asset::FurMaterialTextureSlotCount && state->Status == State::Loading; ++i)
        {
            const auto& ref = state->Desc.Textures[i];
            if (ref.LogicalPath.empty())
            {
                continue;
            }
            const auto encoding = static_cast<Slot>(i) == Slot::Albedo ? TextureColorEncoding::Srgb : TextureColorEncoding::Default;
            const uint32_t pendingBefore = state->Pending;
            const uint32_t request = textures.LoadTextureAsync(
                "Assets/" + ref.LogicalPath,
                [weakState, i](TextureHandle handle)
                {
                    if (auto current = weakState.lock())
                    {
                        current->FinishTexture(i, handle);
                    }
                },
                encoding);
            // 戻り値 0 は即時完了か受付拒否。状態も残りの件数も変わらなければ受付拒否と判断する。
            if (request == 0 && state->Status == State::Loading && state->Pending == pendingBefore)
            {
                state->FinishTexture(i, TextureHandle::Invalid());
            }
        }
        return GetState() != State::Failed;
    }

    void FurMaterialAsset::Reset()
    {
        m_State->Status = State::Empty;
        if (m_State->Material.IsValid())
        {
            m_State->Resources->Materials().Release(m_State->Material);
        }
        *m_State = SharedState{};
    }

    FurMaterialAssetState FurMaterialAsset::GetState() const
    {
        m_State->CheckCancellation();
        return m_State->Status;
    }

    const Container::AnsiString& FurMaterialAsset::GetError() const
    {
        m_State->CheckCancellation();
        return m_State->Error;
    }

    const Container::AnsiString& FurMaterialAsset::GetLogicalPath() const
    {
        return m_State->LogicalPath;
    }

    MaterialHandle FurMaterialAsset::GetMaterial() const
    {
        return GetState() == State::Ready ? m_State->Material : MaterialHandle::Invalid();
    }

    const Asset::FurMaterialDesc& FurMaterialAsset::GetDesc() const
    {
        return m_State->Desc;
    }

    uint64_t FurMaterialAsset::GetRevision() const
    {
        const auto* data = m_State->Material.IsValid() ? m_State->Resources->Materials().GetData(m_State->Material) : nullptr;
        return data ? data->Revision : 0;
    }

    bool FurMaterialAsset::SetValues(const FurParams& params, const FurRegion* regions, uint32_t regionCount)
    {
        if (GetState() != State::Ready || regionCount > FurMaxRegionCount || (regionCount != 0 && !regions))
        {
            return false;
        }

        auto candidate = m_State->Desc;
        candidate.Params = params;
        candidate.RegionCount = regionCount;
        for (uint32_t i = 0; i < regionCount; ++i)
        {
            candidate.Regions[i] = regions[i];
        }
        if (!Asset::IsValidFurMaterialValues(candidate) ||
            !m_State->Resources->Materials().Update(m_State->Material, m_State->MakeMaterial(candidate)))
        {
            return false;
        }
        m_State->Desc = std::move(candidate);
        return true;
    }

    bool FurMaterialAsset::SaveJson(Container::AnsiString& outPath, Container::AnsiString& outError) const
    {
        outPath.clear();
#if NORVES_BUILD_DEVELOPMENT
        if (GetState() != State::Ready)
        {
            outError = "読み込みが完了したファー材質だけを保存できます。";
            return false;
        }
        Container::VariableArray<uint8_t> bytes;
        if (!Asset::WriteFurMaterialJson(m_State->Desc, bytes, outError))
        {
            return false;
        }

        // AssetFileReader と同じく、ルートの指定がなければ実行時の資産ルートを使う。
        const auto& looseRoot = m_State->Assets->GetLooseAssetRoot();
        const auto& root = looseRoot.empty() ? GEngine.GetRuntimePaths().GetAssetRoot() : looseRoot;
        const auto path = Asset::AssetPath::Normalize(m_State->LogicalPath, root);
        const auto& joined = path.GetResolvedPath();
        const auto absolute = Asset::AssetPath::Normalize(joined);
        if (!path.HasLogicalPath() || !absolute.IsAbsolute() || joined.find("/../") != joined.npos ||
            (root.size() == 2 && root[1] == ':'))
        {
            outError = "ファー材質の保存先を特定できませんでした。";
            return false;
        }
        const auto& file = absolute.GetResolvedPath();
        if (!Platform::CreateDirectories(Platform::GetParentPath(file)).bSuccess)
        {
            outError = "ファー材質の保存先のディレクトリを作成できませんでした。";
            return false;
        }
        if (!Platform::WriteFileAtomic(file, {bytes.data(), bytes.size()}, false).bSuccess)
        {
            outError = "ファー材質の JSON を保存できませんでした。";
            return false;
        }
        outPath = file;
        return true;
#else
        outError = "ファー材質の JSON は開発ビルドでのみ保存できます。";
        return false;
#endif
    }
} // namespace NorvesLib::Core::Rendering
