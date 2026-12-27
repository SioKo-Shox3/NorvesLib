#pragma once

#include <cstdint>
#include "Container/PointerTypes.h"
#include "Container/Containers.h"

namespace NorvesLib::RHI
{
    using NorvesLib::Core::Container::DynamicPointerCast;
    using NorvesLib::Core::Container::MakeShared;
    using NorvesLib::Core::Container::StaticPointerCast;
    using NorvesLib::Core::Container::TSharedPtr;

    /**
     * @brief レンダリングAPIの種類を定義する列挙型
     */
    enum class API
    {
        None,
        DirectX11,
        DirectX12,
        Vulkan,
        OpenGL
    };

    /**
     * @brief フォーマット列挙型
     */
    enum class Format
    {
        UNKNOWN,
        R8_UNORM,
        R8G8_UNORM,
        R8G8B8A8_UNORM,
        R8G8B8A8_SRGB,
        B8G8R8A8_UNORM,
        B8G8R8A8_SRGB,
        R16_FLOAT,
        R16G16_FLOAT,
        R16G16B16A16_FLOAT,
        R32_FLOAT,
        R32G32_FLOAT,
        R32G32B32_FLOAT,
        R32G32B32A32_FLOAT,
        D16_UNORM,
        D24_UNORM_S8_UINT,
        D32_FLOAT,
        // 既存の値を変えないよう末尾へ足す。
        R16_UNORM,
        BC1_UNORM,
        BC1_SRGB,
        BC4_UNORM,
        BC5_UNORM,
        BC7_UNORM,
        BC7_SRGB,
        // 整数形式（ビジビリティバッファの ID など。クリア値は整数で渡す）。
        R32_UINT,
        R32G32_UINT,
        R16G16_UNORM,
        R10G10B10A2_UNORM,
        R11G11B10_FLOAT,
        BC3_UNORM,
        BC3_SRGB,
        BC6H_UFLOAT
    };

    /**
     * @brief 提示面の色空間
     */
    enum class PresentationColorSpace : uint8_t
    {
        Unknown,
        Rec709D65,
        Rec2020D65
    };

    /**
     * @brief 提示面の伝達関数
     */
    enum class PresentationTransfer : uint8_t
    {
        Unknown,
        SRGB,
        Linear, // scRGB の拡張範囲を扱う線形伝達
        PQ      // SMPTE ST 2084
    };

    /**
     * @brief 提示面の色空間、伝達関数と基準輝度
     */
    struct PresentationSurfaceDesc
    {
        PresentationColorSpace ColorSpace = PresentationColorSpace::Unknown;
        PresentationTransfer Transfer = PresentationTransfer::Unknown;
        bool bHdr = false;
        // 符号化前の線形値 1.0 に対応する輝度（nit）。SDR は表示側で決まるため 0 とする。
        float ReferenceWhiteNits = 0.0f;
    };

    /**
     * @brief 提示面に書き込む色の符号化経路
     */
    enum class PresentationEncodePath : uint8_t
    {
        Unsupported,
        HardwareSRGB,
        ShaderOETF,
        ScRgbLinear,
        Hdr10Pq
    };

    inline constexpr float kDefaultPresentationPaperWhiteNits = 203.0f; // ITU-R BT.2408 の基準白
    inline constexpr float kDefaultPresentationPeakNits = 1000.0f;

    inline bool IsPresentationSrgbFormat(Format format)
    {
        return format == Format::R8G8B8A8_SRGB || format == Format::B8G8R8A8_SRGB;
    }

    inline bool IsPresentationUnormFormat(Format format)
    {
        return format == Format::R8G8B8A8_UNORM || format == Format::B8G8R8A8_UNORM;
    }

    // エンジンが各形式と組み合わせる提示面を返す。
    inline PresentationSurfaceDesc DescribePresentationSurface(Format format)
    {
        if (IsPresentationSrgbFormat(format) || IsPresentationUnormFormat(format))
        {
            return {PresentationColorSpace::Rec709D65, PresentationTransfer::SRGB, false, 0.0f};
        }
        if (format == Format::R16G16B16A16_FLOAT)
        {
            return {PresentationColorSpace::Rec709D65, PresentationTransfer::Linear, true, 80.0f};
        }
        if (format == Format::R10G10B10A2_UNORM)
        {
            return {PresentationColorSpace::Rec2020D65, PresentationTransfer::PQ, true, 10000.0f};
        }
        return {};
    }

    inline PresentationEncodePath GetPresentationEncodePath(const PresentationSurfaceDesc& surface, Format format)
    {
        const PresentationSurfaceDesc expected = DescribePresentationSurface(format);
        if (surface.ColorSpace != expected.ColorSpace || surface.Transfer != expected.Transfer)
        {
            return PresentationEncodePath::Unsupported;
        }

        switch (surface.Transfer)
        {
        case PresentationTransfer::SRGB:
            return IsPresentationSrgbFormat(format) ? PresentationEncodePath::HardwareSRGB
                                                    : PresentationEncodePath::ShaderOETF;
        case PresentationTransfer::Linear:
            return PresentationEncodePath::ScRgbLinear;
        case PresentationTransfer::PQ:
            return PresentationEncodePath::Hdr10Pq;
        default:
            return PresentationEncodePath::Unsupported;
        }
    }

    inline bool IsSupportedPresentationSurface(const PresentationSurfaceDesc& surface, Format format)
    {
        return GetPresentationEncodePath(surface, format) != PresentationEncodePath::Unsupported;
    }

    // シェーダーに渡す番号は列挙値とは異なる。
    inline uint32_t GetPresentationShaderEncodePath(PresentationEncodePath path)
    {
        switch (path)
        {
        case PresentationEncodePath::ShaderOETF:
            return 1u;
        case PresentationEncodePath::ScRgbLinear:
            return 2u;
        case PresentationEncodePath::Hdr10Pq:
            return 3u;
        case PresentationEncodePath::HardwareSRGB:
        case PresentationEncodePath::Unsupported:
        default:
            return 0u;
        }
    }

    /**
     * @brief 表示用の blit シェーダーに渡す符号化定数
     *
     * std140 の先頭 16 バイトに経路、ペーパーホワイト、ピーク輝度とパディングを置き、
     * 後半 16 バイトは予約領域とする。
     */
    struct PresentationEncodeParams
    {
        uint32_t EncodePath = 0;
        float PaperWhiteNits = kDefaultPresentationPaperWhiteNits;
        float PeakNits = kDefaultPresentationPeakNits;
        uint32_t _pad0 = 0;
        uint32_t _pad1 = 0;
        uint32_t _pad2 = 0;
        uint32_t _pad3 = 0;
        uint32_t _pad4 = 0;
    };
    static_assert(sizeof(PresentationEncodeParams) == 32, "提示用の符号化定数は 32 バイトである必要があります");

    inline PresentationEncodeParams MakePresentationEncodeParams(
        const PresentationSurfaceDesc& surface, Format format,
        float paperWhiteNits = kDefaultPresentationPaperWhiteNits,
        float peakNits = kDefaultPresentationPeakNits)
    {
        return {GetPresentationShaderEncodePath(GetPresentationEncodePath(surface, format)), paperWhiteNits, peakNits};
    }

    /**
     * @brief テクスチャ次元の種類
     */
    enum class TextureDimension
    {
        Texture1D,
        Texture2D,
        Texture3D
    };

    /**
     * @brief リソースの使用方法を定義するフラグ
     */
    enum class ResourceUsage : uint32_t
    {
        None = 0,
        ShaderRead = 1 << 0,
        ShaderWrite = 1 << 1,
        RenderTarget = 1 << 2,
        DepthStencil = 1 << 3,
        TransferSrc = 1 << 4,
        TransferDst = 1 << 5,
        VertexBuffer = 1 << 6,
        IndexBuffer = 1 << 7,
        ConstantBuffer = 1 << 8,
        StorageBuffer = 1 << 9,       // ストレージバッファ（SSBO）
        IndirectBuffer = 1 << 10,     // 間接描画・間接ディスパッチの引数バッファ
        BufferDeviceAddress = 1 << 11, // バッファのdevice addressを要求
        ShaderResource = ShaderRead,  // エイリアス: 互換性のため
        UnorderedAccess = ShaderWrite // エイリアス: 互換性のため
    };

    inline ResourceUsage operator|(ResourceUsage a, ResourceUsage b)
    {
        return static_cast<ResourceUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    inline ResourceUsage operator&(ResourceUsage a, ResourceUsage b)
    {
        return static_cast<ResourceUsage>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }

    /**
     * @brief シェーダーのステージを表す列挙型
     */
    enum class ShaderStage : uint32_t
    {
        None = 0,
        Vertex = 1 << 0,
        Hull = 1 << 1,
        Domain = 1 << 2,
        Geometry = 1 << 3,
        Pixel = 1 << 4,
        Compute = 1 << 5,
        RayGen = 1 << 6,
        Miss = 1 << 7,
        ClosestHit = 1 << 8,
        AnyHit = 1 << 9,
        Intersection = 1 << 10,
        Callable = 1 << 11,
        AllRayTracing = RayGen | Miss | ClosestHit | AnyHit | Intersection | Callable,
        // Allは既存のラスタ・計算ステージ集合を維持する。
        All = Vertex | Hull | Domain | Geometry | Pixel | Compute
    };

    inline ShaderStage operator|(ShaderStage a, ShaderStage b)
    {
        return static_cast<ShaderStage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    inline ShaderStage operator&(ShaderStage a, ShaderStage b)
    {
        return static_cast<ShaderStage>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }

    /**
     * @brief インデックスバッファの要素型
     */
    enum class IndexType : uint8_t
    {
        Uint16,
        Uint32
    };

    /**
     * @brief プリミティブトポロジーの種類
     */
    enum class PrimitiveTopology
    {
        PointList,
        LineList,
        LineStrip,
        TriangleList,
        TriangleStrip
    };

    /**
     * @brief カラーブレンド係数
     */
    enum class BlendFactor
    {
        Zero,
        One,
        SrcColor,
        InvSrcColor,
        SrcAlpha,
        InvSrcAlpha,
        DstAlpha,
        InvDstAlpha,
        DstColor,
        InvDstColor
    };

    /**
     * @brief ブレンド操作
     */
    enum class BlendOp
    {
        Add,
        Subtract,
        RevSubtract,
        Min,
        Max
    };

    /**
     * @brief 比較関数
     */
    enum class CompareFunc
    {
        Never,
        Less,
        Equal,
        LessEqual,
        Greater,
        NotEqual,
        GreaterEqual,
        Always
    };

    /**
     * @brief フィルモード
     */
    enum class FillMode
    {
        Wireframe,
        Solid
    };

    /**
     * @brief カリングモード
     */
    enum class CullMode
    {
        None,
        Front,
        Back
    };

    /**
     * @brief ステンシル操作
     */
    enum class StencilOp
    {
        Keep,
        Zero,
        Replace,
        IncrSat,
        DecrSat,
        Invert,
        Incr,
        Decr
    };

    /**
     * @brief ポリゴンモード（塗りつぶし方法）
     */
    enum class PolygonMode
    {
        Fill,
        Line,
        Point
    };

    /**
     * @brief 前面の定義
     */
    enum class FrontFace
    {
        CounterClockwise,
        Clockwise
    };

    /**
     * @brief 比較演算子
     */
    enum class CompareOp
    {
        Never,
        Less,
        Equal,
        LessOrEqual,
        Greater,
        NotEqual,
        GreaterOrEqual,
        Always
    };

    /**
     * @brief カラー書き込みマスク
     */
    enum class ColorWriteMask : uint32_t
    {
        None = 0,
        R = 1 << 0,
        G = 1 << 1,
        B = 1 << 2,
        A = 1 << 3,
        All = R | G | B | A
    };

    inline ColorWriteMask operator|(ColorWriteMask a, ColorWriteMask b)
    {
        return static_cast<ColorWriteMask>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }

    inline ColorWriteMask operator&(ColorWriteMask a, ColorWriteMask b)
    {
        return static_cast<ColorWriteMask>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }

    /**
     * @brief テクスチャアドレスモード
     */
    enum class TextureAddressMode
    {
        Wrap,
        Mirror,
        Clamp,
        Border,
        MirrorOnce
    };

    /**
     * @brief フィルタモード
     */
    enum class FilterMode
    {
        Point,
        Linear,
        Anisotropic
    };

    /**
     * @brief リソースの状態を示す列挙型
     * GPUメモリ管理とバリアに使用
     */
    enum class ResourceState
    {
        Undefined,
        Common,
        VertexBuffer,
        ConstantBuffer,
        IndexBuffer,
        RenderTarget,
        UnorderedAccess,
        DepthWrite,
        DepthRead,
        ShaderResource,
        StreamOut,
        IndirectArgument,
        CopyDest,
        CopySource,
        ResolveDest,
        ResolveSource,
        Present,
        GenericRead,
        RayTracingStorage,
        // CPU から写像して読むバッファ（GPU の書き込みの後にホストの読み取りへ見せる。テクスチャには使わない）
        HostRead,
        // フラグメントシェーダーが storage buffer へ書く（VT の要求など。UnorderedAccess はコンピュート段の対応で、フラグメント段を含まない）
        PixelShaderWrite
    };

    /**
     * @brief ディスクリプタタイプ
     */
    enum class DescriptorType
    {
        UniformBuffer,
        SampledImage,
        Sampler,
        StorageBuffer,
        StorageImage,
        UniformTexelBuffer,
        StorageTexelBuffer,
        CombinedImageSampler,
        AccelerationStructure
    };

    /**
     * @brief ディスクリプタバインディング記述子
     */
    struct DescriptorBindingDesc
    {
        uint32_t binding = 0;                                ///< バインディングポイント
        DescriptorType type = DescriptorType::UniformBuffer; ///< ディスクリプタタイプ
        ShaderStage stages = ShaderStage::All;               ///< シェーダーステージ
        uint32_t count = 1;                                  ///< ディスクリプタ数
    };

    /**
     * @brief リソースタイプ
     */
    enum class ResourceType
    {
        Unknown,
        Buffer,
        Texture,
        Sampler,
        RenderPass,
        Framebuffer,
        Pipeline,
        DescriptorSet
    };

    /**
     * @brief パイプラインタイプ
     */
    enum class PipelineType
    {
        Graphics,
        Compute,
        RayTracing
    };

    /**
     * @brief アタッチメントロード操作
     */
    enum class AttachmentLoadOp
    {
        Load,
        Clear,
        DontCare
    };

    /**
     * @brief アタッチメントストア操作
     */
    enum class AttachmentStoreOp
    {
        Store,
        DontCare
    };

    /**
     * @brief 頂点入力レート
     */
    enum class VertexInputRate
    {
        Vertex,
        Instance
    };

    /**
     * @brief 頂点バインディング記述子
     */
    struct VertexBindingDesc
    {
        uint32_t binding = 0;
        uint32_t stride = 0;
        VertexInputRate inputRate = VertexInputRate::Vertex;
    };

    /**
     * @brief 頂点属性記述子
     */
    struct VertexAttributeDesc
    {
        uint32_t location = 0;
        uint32_t binding = 0;
        Format format = Format::R32G32B32A32_FLOAT;
        uint32_t offset = 0;
    };

    /**
     * @brief ラスタライザステート
     */
    struct RasterState
    {
        PolygonMode polygonMode = PolygonMode::Fill;
        CullMode cullMode = CullMode::Back;
        FrontFace frontFace = FrontFace::CounterClockwise;
        bool depthClampEnable = false;
        bool depthBiasEnable = false;
        float depthBiasConstantFactor = 0.0f;
        float depthBiasClamp = 0.0f;
        float depthBiasSlopeFactor = 0.0f;
        float lineWidth = 1.0f;
    };

    /**
     * @brief ステンシル面操作記述子
     */
    struct StencilFaceDesc
    {
        StencilOp failOp = StencilOp::Keep;
        StencilOp passOp = StencilOp::Keep;
        StencilOp depthFailOp = StencilOp::Keep;
        CompareOp compareOp = CompareOp::Never;
        uint32_t compareMask = 0xFF;
        uint32_t writeMask = 0xFF;
        uint32_t reference = 0;
    };

    /**
     * @brief デプスステンシルステート
     */
    struct DepthStencilState
    {
        bool depthTestEnable = true;
        bool depthWriteEnable = true;
        CompareOp depthCompareOp = CompareOp::Less;
        bool depthBoundsTestEnable = false;
        bool stencilTestEnable = false;
        StencilFaceDesc frontFace;
        StencilFaceDesc backFace;
    };

    /**
     * @brief ブレンドアタッチメント記述子
     */
    struct BlendAttachmentDesc
    {
        bool blendEnable = false;
        BlendFactor srcColorBlendFactor = BlendFactor::One;
        BlendFactor dstColorBlendFactor = BlendFactor::Zero;
        BlendOp colorBlendOp = BlendOp::Add;
        BlendFactor srcAlphaBlendFactor = BlendFactor::One;
        BlendFactor dstAlphaBlendFactor = BlendFactor::Zero;
        BlendOp alphaBlendOp = BlendOp::Add;
        ColorWriteMask colorWriteMask = ColorWriteMask::All;
    };

    /**
     * @brief ブレンドステート
     */
    struct BlendState
    {
        Core::Container::VariableArray<BlendAttachmentDesc> attachments;
        float blendConstants[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    };

    // 前方宣言
    class IDevice;
    class ICommandList;
    class IBuffer;
    class IAccelerationStructure;
    class ITexture;
    class ISampler;
    class IRenderPass;
    class IFramebuffer;
    class IShader;
    class IShaderCompiler;
    class IPipeline;
    class ISwapChain;
    class IDescriptorSet;

    // スマートポインタの定義
    using DevicePtr = TSharedPtr<IDevice>;
    using CommandListPtr = TSharedPtr<ICommandList>;
    using BufferPtr = TSharedPtr<IBuffer>;
    using AccelerationStructurePtr = TSharedPtr<IAccelerationStructure>;
    using TexturePtr = TSharedPtr<ITexture>;
    using SamplerPtr = TSharedPtr<ISampler>;
    using RenderPassPtr = TSharedPtr<IRenderPass>;
    using FramebufferPtr = TSharedPtr<IFramebuffer>;
    using ShaderPtr = TSharedPtr<IShader>;
    using PipelinePtr = TSharedPtr<IPipeline>;
    using SwapChainPtr = TSharedPtr<ISwapChain>;
    using DescriptorSetPtr = TSharedPtr<IDescriptorSet>;
    using ShaderCompilerPtr = TSharedPtr<IShaderCompiler>;

} // namespace NorvesLib::RHI
