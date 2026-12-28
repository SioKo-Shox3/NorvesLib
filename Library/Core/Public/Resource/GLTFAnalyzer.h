#pragma once

#include "Container/Containers.h"
#include "Delegate/Delegate.h"
#include "Rendering/RenderResourceContexts.h"
#include "Rendering/RenderTypes.h"
#include "Resource/SkeletalGltfData.h"

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Core::ResourceIO
{
    struct GLTFAnalyzerShutdownTestAccess;
    /**
     * @brief Analyzes a glTF file and builds a renderable model resource.
     */
    class GLTFAnalyzer
    {
    public:
        /**
         * @brief glTF を同期で読み込み、モデルを作る。材質画像の読み込み方式は呼び出し時の設定で決める。
         * @param gltfPath glTF ファイルのパス。
         * @param resources GPU 資源の作成に使う Textures と MegaGeometry。
         * @return モデルのハンドル。失敗時は Invalid。
         */
        static Rendering::ModelHandle LoadModel(const Container::String& gltfPath,
                                                Rendering::ModelLoadResourceContext resources);

        /**
         * @brief GPU資源を作らず骨格glTFをdecodeする。縮約は明示options指定時だけ行う。
         */
        static Skeletal::SkeletalGltfDecodeResult AnalyzeSkeletal(const Container::String& gltfPath,
            const Skeletal::SkeletalGltfDecodeOptions* decodeOptions = nullptr);

        /**
         * @brief モデルを非同期で読み込み、メインスレッドで GPU 資源を作る。
         * CookedOnly では gltfPath を論理パスとして、要求時の AssetSystem でクック済みのモデルを読み込む。
         * どちらの読み方でも、要求の取り消し、完了までの待機、保留件数の数え方は同じ。
         * 材質画像の読み込み方式は要求時の設定で決める。
         * @param gltfPath glTF ファイルのパス。CookedOnly ではモデルの論理パス。
         * @param resources GPU 資源の作成に使う Textures と MegaGeometry。
         * @param callback 完了時にモデルのハンドルを受け取る任意のコールバック。
         * @return 要求番号。パス、読み込み方式、AssetSystem が同じ読み込み中の要求には同じ番号を返す。失敗時は 0。
         */
        static uint32_t LoadModelAsync(const Container::String& gltfPath,
                                       Rendering::ModelLoadResourceContext resources,
                                       Delegate<void, Rendering::ModelHandle> callback = {});

        /**
         * @brief 完了した要求ごとに、要求時の設定で決めた材質画像の読み込み方式で GPU 資源を作る。
         * @param resources GPU 資源の作成に使う Textures と MegaGeometry。
         * @param maxLoadsPerFrame このフレームで処理する要求数の上限。0 は無制限。
         * @return 取り消しや失敗を含め、処理した要求の数。
         */
        static uint32_t FlushCompletedModelLoads(Rendering::ModelLoadResourceContext resources,
                                                 uint32_t maxLoadsPerFrame = 1);

        /**
         * @brief Cancels a single in-flight asynchronous glTF model load.
         * @param requestId The id returned from LoadModelAsync. 0 is a no-op.
         *
         * After cancellation the completion callback will NOT fire. If the load
         * already produced a model by the time it is flushed, the loader releases
         * it itself, so no resource leaks. Safe to call from the game thread.
         */
        static void CancelModelLoad(uint32_t requestId);

        /**
         * @brief Detaches and waits for pending asynchronous glTF model loads without invoking callbacks.
         */
        static void CancelPendingModelLoadsAndWait();

        /**
         * @brief Gets the number of pending asynchronous glTF model loads.
         * @return Pending request count.
         */
        static uint32_t GetPendingAsyncModelLoadCount();

    private:
        friend class NorvesLib::Core::Rendering::RenderWorld;
        friend struct GLTFAnalyzerShutdownTestAccess;

        static void CloseAsyncAssetLoadAdmissionAndWait();
        static void ReopenAsyncAssetLoadAdmission();
    };

} // namespace NorvesLib::Core::ResourceIO
