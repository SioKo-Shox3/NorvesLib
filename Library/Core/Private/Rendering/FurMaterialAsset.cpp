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

#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using Slot = Asset::FurMaterialTextureSlot;
        using State = FurMaterialAssetState;

        constexpr const char* MapLoadError = "参照先のマップを読み込めなかったため、ファー材質の読み込みに失敗しました。";
        constexpr const char* SrgbMapError = "このマップは sRGB なので使えません。線形の形式で焼き直してください。";
        constexpr const char* SlotNames[] = {"albedo", "normal", "length", "flow", "densityClump", "region"};
        static_assert(sizeof(SlotNames) / sizeof(SlotNames[0]) == Asset::FurMaterialTextureSlotCount);

        enum class RegionMapReadStatus
        {
            Failed,
            UnsupportedFormat,
            Success
        };

        struct RegionMapReadResult
        {
            RegionMapReadStatus Status = RegionMapReadStatus::Failed;
            Container::TSharedPtr<const FurRegionMap> Map;
        };

        RegionMapReadResult ReadRegionMap(TextureResources& textures, const Container::AnsiString& logicalPath)
        try
        {
            const auto prepared = textures.PrepareTextureAssetForWorker("Assets/" + logicalPath, {}, "main_render");
            TextureAssetLooseDecodeResult decoded;
            Container::Span<const uint8_t> pixels;
            uint32_t width, height;
            size_t stride;
            if (prepared.HasCookedPayload())
            {
                const auto& cooked = prepared.Payload->Texture;
                using Pixel = Asset::CookedTexturePixelFormat;
                if (cooked.LayerCount != 1 || cooked.ColorSpace != Asset::CookedTextureColorSpace::Linear ||
                    cooked.StoredColorSpace != Asset::CookedTextureColorSpace::Linear ||
                    (cooked.PixelFormat != Pixel::R8UNorm && cooked.PixelFormat != Pixel::RG8UNorm &&
                     cooked.PixelFormat != Pixel::RGBA8UNorm))
                {
                    return {RegionMapReadStatus::UnsupportedFormat, {}};
                }
                width = cooked.Width;
                height = cooked.Height;
                stride = Asset::GetCookedTextureBytesPerPixel(cooked.PixelFormat);
                pixels = cooked.GetMipBytes(0);
            }
            else if (prepared.ShouldUseLooseFallback())
            {
                decoded = TextureAssetLoader::DecodeLooseFallbackForMainRender(
                    prepared.RequestPath, prepared.LogicalPath, prepared.ResolvedFallbackPath);
                if (!decoded.bSuccess)
                {
                    return {};
                }
                using Format = TextureCreateInfo::Format;
                switch (decoded.CreateInfo.PixelFormat)
                {
                case Format::R8_UNORM:
                    stride = 1;
                    break;
                case Format::RG8_UNORM:
                    stride = 2;
                    break;
                case Format::RGBA8_UNORM:
                    stride = 4;
                    break;
                default:
                    return {RegionMapReadStatus::UnsupportedFormat, {}};
                }
                width = decoded.CreateInfo.Width;
                height = decoded.CreateInfo.Height;
                pixels = decoded.PixelData;
            }
            else
            {
                return {};
            }

            const uint64_t count = static_cast<uint64_t>(width) * height;
            if (count == 0 || pixels.size() % stride != 0 || pixels.size() / stride != count)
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
            if (!textures.IsPreparedTextureAssetCurrent(prepared))
            {
                return {};
            }
            return {RegionMapReadStatus::Success, std::move(map)};
        }
        catch (...)
        {
            return {};
        }

        struct OwnedRegionTexture
        {
            Container::String Path;
            TextureHandle Handle;

            void Release(TextureResources& textures)
            {
                if (Handle.IsValid())
                {
                    textures.ReleaseCachedTexture(Path, TextureColorEncoding::Default, std::exchange(Handle, {}));
                }
            }
        };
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
        // 描画に渡す参照。画素から作った領域マップだけをこの材質が所有し、ほかはキャッシュが所有する。
        TextureHandle Textures[Asset::FurMaterialTextureSlotCount];
        OwnedRegionTexture ActiveRegion;
        OwnedRegionTexture PendingRegion;
        Container::TSharedPtr<const FurRegionMap> FurRegionTexels;
        bool bNormalTwoChannel = false;
        uint32_t Pending = 0;
        uint64_t CancelSerial = 0;

        bool Fail(Container::AnsiString reason)
        {
            Error = std::move(reason);
            Status = State::Failed;
            PendingRegion.Release(Resources->Textures());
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
            // 材質の登録が新しいテクスチャと写しに切り替わってから、前のテクスチャを手放す。
            ActiveRegion.Release(Resources->Textures());
            ActiveRegion = std::exchange(PendingRegion, {});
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
                FailTexture(index, MapLoadError);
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
            else if (slot == Slot::Region && !FurRegionTexels)
            {
                NORVES_LOG_WARNING("FurMaterialAsset", "領域マップを CPU に写せないため、この材質からは水滴を出しません。path=%s",
                                   Desc.Textures[index].LogicalPath.c_str());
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
            m_State->Status = State::Empty;
            state->Material = std::exchange(m_State->Material, {});
            state->ActiveRegion = std::exchange(m_State->ActiveRegion, {});
            m_State->PendingRegion.Release(resources.Textures());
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
            const auto slot = static_cast<Slot>(i);
            if (slot == Slot::Region)
            {
                auto result = ReadRegionMap(textures, ref.LogicalPath);
                if (result.Status == RegionMapReadStatus::Failed)
                {
                    state->FailTexture(i, MapLoadError);
                    return false;
                }
                state->FurRegionTexels = std::move(result.Map);
            }
            const uint32_t pendingBefore = state->Pending;
            uint32_t request;
            if (slot == Slot::Region && state->FurRegionTexels)
            {
                const auto& map = *state->FurRegionTexels;
                TextureCreateInfo info;
                info.Width = map.Width;
                info.Height = map.Height;
                info.PixelFormat = TextureCreateInfo::Format::R8_UNORM;
                info.MipLevels = 1;
                info.DebugName = ref.LogicalPath;
                request = textures.CreateTextureAsyncFromPixels(
                    info, map.RegionIds,
                    [weakState, i, &textures, path = "Assets/" + ref.LogicalPath](TextureHandle handle) mutable
                    {
                        // Reset や破棄の後でも、作成元にハンドルを返せるようにする。
                        auto current = weakState.lock();
                        if (!current || current->Status != State::Loading)
                        {
                            OwnedRegionTexture{std::move(path), handle}.Release(textures);
                            return;
                        }
                        // 取り消しや検査の失敗でも Fail が手放せるよう、先に預ける。
                        current->PendingRegion = {std::move(path), handle};
                        current->FinishTexture(i, handle);
                    });
            }
            else
            {
                const auto encoding = slot == Slot::Albedo ? TextureColorEncoding::Srgb : TextureColorEncoding::Default;
                request = textures.LoadTextureAsync(
                    "Assets/" + ref.LogicalPath,
                    [weakState, i](TextureHandle handle)
                    {
                        if (auto current = weakState.lock())
                        {
                            current->FinishTexture(i, handle);
                        }
                    },
                    encoding);
            }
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
        if (m_State->Resources)
        {
            auto& textures = m_State->Resources->Textures();
            m_State->ActiveRegion.Release(textures);
            m_State->PendingRegion.Release(textures);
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

#if NORVES_BUILD_DEVELOPMENT
    Container::AnsiString FurMaterialAsset::GetSourceJsonPath() const
    {
        if (GetState() != State::Ready)
        {
            return {};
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
            return {};
        }
        return absolute.GetResolvedPath();
    }

    bool FurMaterialAsset::ReloadJsonValues(bool bKeepShellLevels)
    {
        const auto path = GetSourceJsonPath();
        Container::VariableArray<uint8_t> bytes;
        if (path.empty() || !Platform::ReadFileBytes(path, bytes).bSuccess)
        {
            return false;
        }

        Asset::FurMaterialDesc loaded;
        Container::AnsiString error;
        if (!Asset::ParseFurMaterialJson(bytes, loaded, error))
        {
            return false;
        }
        if (bKeepShellLevels)
        {
            const auto& current = GetDesc().Params;
            loaded.Params.LayerCount = current.LayerCount;
            loaded.Params.LodLevelCount = current.LodLevelCount;
            for (uint32_t i = 0; i < FurMaxLodLevelCount; ++i)
            {
                loaded.Params.LodLevels[i] = current.LodLevels[i];
            }
        }
        return SetValues(loaded.Params, loaded.Regions, loaded.RegionCount);
    }
#endif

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

        const auto file = GetSourceJsonPath();
        if (file.empty())
        {
            outError = "ファー材質の保存先を特定できませんでした。";
            return false;
        }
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
