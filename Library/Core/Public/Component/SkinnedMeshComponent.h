#pragma once
#include "Animation/SkeletalPoseBuilder.h"

#include "Animation/SkeletalAnimationSampler.h"
#include "Animation/SkeletalAssetResource.h"
#include "Asset/AssetBinding.h"
#include "Component.h"
#include "Ecs/EcsRenderTypes.h"
#include "Math/Matrix4x4.h"
#include "Rendering/SkinnedMeshTypes.h"
#include "Resource/SkeletalMaterialBindings.h"

namespace NorvesLib::Core::Rendering
{
    class MaterialResources;
} // namespace NorvesLib::Core::Rendering

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent : public Component
    {
        REFLECTION_CLASS(SkinnedMeshComponent, Component)

    public:
        SkinnedMeshComponent();
        explicit SkinnedMeshComponent(const FieldInitializer* initializer);
        explicit SkinnedMeshComponent(const IUnknown* sourceObject);
        ~SkinnedMeshComponent() override;

        Ecs::EcsComponentRowKind GetEcsRowKind() const override { return Ecs::EcsComponentRowKind::SkinnedMesh; }
        void CollectRenderResourceRefs(Container::VariableArray<Rendering::RenderResourceRef>& out) const override;

        void Initialize() override;
        void Finalize() override;
        void BeginPlay() override;
        void OnPropertyApplied(const ClassProperty& property) override;
        /// Animation の群の本体（World の順序付きの系が呼ぶ）。再生中の clip の時刻を進める
        void AdvanceAnimationTime(float deltaTime);
        /// PoseFinalize の群の本体。外部（Animator）が姿勢を渡していなければ dirty な姿勢を評価する
        void TickPoseFinalizeGroup();

        void SetSkeletalAsset(const Container::TSharedPtr<SkeletalAssetResource>& asset);
        void SetSkeletalAsset(const Container::TSharedPtr<SkeletalAssetResource>& asset, Container::StringView sourcePath);
        const Container::TSharedPtr<SkeletalAssetResource>& GetSkeletalAsset() const;
        const SkeletalAssetRef& GetSkeletalAssetPath() const { return SkeletalAssetPath.Get(); }
        void SetSkeletalAssetPath(const SkeletalAssetRef& reference);
        const TextureAssetRef& GetMaterialTexture() const { return MaterialTexture.Get(); }
        void SetMaterialTexture(const TextureAssetRef& reference);
        // 同aggregateに属する明示clipだけを受理する。空なら明示選択を外し、失敗時は旧選択を保持する。
        [[nodiscard]] bool SetAnimationClip(const Container::TSharedPtr<AnimationClipResource>& clip);
        // 明示選択が無い場合だけ旧先頭別名を使う。membership喪失時は空でfallbackしない。
        Container::TSharedPtr<AnimationClipResource> GetAnimationClip() const;

        void SetMeshNodeGlobalTransform(const Math::Matrix4x4& transform);
        const Math::Matrix4x4& GetMeshNodeGlobalTransform() const;

        void SetAnimationTimeSeconds(float timeSeconds);
        float GetAnimationTimeSeconds() const;
        void SetExternalAnimationDriven(bool enabled);
        bool IsExternalAnimationDriven() const { return m_bExternalAnimationDriven; }
        /// 外部からローカル姿勢を受け取り、適用に成功した姿勢の写しを保持する。
        [[nodiscard]] bool SubmitLocalPose(const Animation::LocalPose&);
        /// 最後に適用できた外部のローカル姿勢の写しを返す。初回の適用前と Finalize 後は空の配列を返す。
        /// 外部駆動や骨格アセットを切り替えたときや、前の姿勢を消してから提出に失敗したときも空になる。
        /// IsExternalAnimationDriven() と IsPoseCurrent() がともに true の間は、現在の姿勢を作ったローカル姿勢と同じ内容を返す。
        /// 参照は次の姿勢の提出、外部駆動の切り替え、骨格アセットの差し替えのいずれかまで有効。
        /// GameThread で読み、Begin から Finish の間は読まない。
        const Animation::LocalPose& GetLastAppliedLocalPose() const noexcept { return m_LastAppliedLocalPose; }
        void SetPlaying(bool bPlaying);
        bool IsPlaying() const;
        void SetLooping(bool bLooping);
        bool IsLooping() const;
        void SetPlaybackRate(float playbackRate);
        float GetPlaybackRate() const;
        // 全 slot の共通材質を設定し、現在の世代の slot 0 の上書きも外す。
        void SetMaterial(Rendering::MaterialHandle material);
        // slot 0 の別名。描画 lease があれば GetMaterial(0) と同じ値を返し、無ければ共通材質を返す。
        Rendering::MaterialHandle GetMaterial() const;
        // SetMaterial(slot, …) は SetSlotMaterial の別名。上書きは描画 lease の handle（mesh の ID と描画世代）に結び付く。
        // 未指定の slot は同じ世代の slot 0 の上書き、それも無ければ共通材質を使う。
        // 世代が変わると共通材質を使う。無効 handle を渡すと指定した slot の上書きが外れる。
        // MaterialTexture で共通材質が変わると、現在の世代の slot 0 の上書きも外れる。
        [[nodiscard]] bool SetMaterial(uint32_t slot, Rendering::MaterialHandle material);
        Rendering::MaterialHandle GetMaterial(uint32_t slot) const;
        /**
         * @brief インスタンスごとの材質値を設定
         * @param index 0 = P0、1 = P1、2 = 予約、3 = 被覆率の乗数（1 で不変）
         * @param value 0 以上ならインスタンスの値、負なら材質の値を使う
         */
        void SetShadingParams(uint32_t index, float value);

        /**
         * @brief インスタンスごとの材質値を取得。範囲外なら -1 を返す
         * @param index 0 = P0、1 = P1、2 = 予約、3 = 被覆率の乗数
         */
        float GetShadingParams(uint32_t index) const;

        /**
         * @brief ディゾルブの閾値をインスタンスの P0 に設定する。0 = 全面が残る、1 = 全面が消える。
         * 負と NaN は未指定で材質の P0 を使い、1 を超える値は 1 に収める。
         * P0 は PaleFlat の消滅度と同じ欄を共有する。
         */
        void SetDissolveThreshold(float threshold);

        /** @brief インスタンスの P0 のディゾルブ閾値を取得する。PaleFlat の消滅度と同じ欄を共有する。 */
        float GetDissolveThreshold() const;

        /** @brief 不透明度を 0〜1 に収めて設定する。NaN は 1 とする */
        void SetOpacity(float opacity);
        /** @brief スキンの不透明度を取得する */
        float GetOpacity() const;

        /**
         * @brief 世界空間の毛の力（毛先の変位の比）を設定する。ファーの材質を付けた slot にだけ効く。
         * いずれかの成分が有限でなければ、全成分を 0 にする。
         */
        void SetFurForce(const Math::Vector3& force);
        /** @brief 世界空間の毛の力を取得する。未設定なら全成分が 0。 */
        const Math::Vector3& GetFurForce() const;

        /**
         * @brief Fur の材質を付けたスロットだけに毛の濡れ度を設定する。1 を超える値は 1 に収める。
         * 指定すると、そのスロットでは SetShadingParams の P0 と材質の P0 より優先する。
         * 負の値と NaN は未指定とし、従来どおり SetShadingParams の P0、材質の P0 の順に使う。
         */
        void SetFurWetness(float wetness);
        /** @brief 毛の濡れ度を取得する。未指定なら -1 を返す。 */
        float GetFurWetness() const;

        uint32_t GetMaterialSlotCount() const;
        int32_t FindMaterialSlot(Container::StringView name) const;
        [[nodiscard]] bool SetSlotMaterial(uint32_t slot, Rendering::MaterialHandle material);
        [[nodiscard]] bool SetSlotMaterial(Container::StringView name, Rendering::MaterialHandle material);
        [[nodiscard]] bool TryGetSlotMaterial(uint32_t slot, Rendering::MaterialHandle& out) const;
        // 描画 lease の現在の世代で、指定スロットに個別設定があるときだけ材質を返す。
        // それ以外は false を返し、out を変更しない。
        [[nodiscard]] bool TryGetSlotMaterialOverride(uint32_t slot, Rendering::MaterialHandle& out) const;
        void SetCastShadow(bool bCastShadow);
        bool CastsShadow() const;

        // 選べる最も細かい LOD を設定する。
        void SetMinLod(uint32_t lod);
        uint32_t GetMinLod() const;
        // アンカー間の描画やゴーストでは 0 を指定して LOD0 に固定する。負の値で固定を解除する。
        void SetForcedLod(int32_t lod);
        int32_t GetForcedLod() const;

        void SetVisible(bool bVisible);
        bool IsVisible() const;

        /// materials を渡すと、Fur の材質の slot の値を proxy の FurSlots へ写す。nullptr なら FurSlots は空。
        [[nodiscard]] bool BuildSkinnedMeshProxy(Rendering::SkinnedMeshProxy& outProxy, const Rendering::MaterialResources* materials = nullptr);

        // 姿勢が最新か（評価し直す必要が無いか）。描画の同期の検査が、副作用なしに proxy を作れるかの判定に使う
        [[nodiscard]] bool IsPoseCurrent() const { return HasCurrentPose(); }

        // dirtyな姿勢だけ評価する。成功した再評価ごとにserialを進める。
        // 同じResourceの内容を直接編集した場合はSetSkeletalAssetで再設定して無効化する。
        [[nodiscard]] bool EvaluatePose();
        /// GameThread 専用。姿勢の評価を準備し、計算が必要なら true を返す。
        /// Begin から Finish まで、このコンポーネントと使用資源の変更・破棄・アンロードを禁止する。
        /// 同じコンポーネントの評価を重ねず、各段のスレッド間の受け渡しは呼び手が同期する。
        [[nodiscard]] bool BeginPoseEvaluation();
        /// GameThread 専用。外部姿勢の計算を準備し、計算が必要なら true を返す。
        /// BeginPoseEvaluation と同じ排他規則に従い、pose は Run の終了まで生存させて変更しない。
        [[nodiscard]] bool BeginSubmitLocalPose(const Animation::LocalPose& pose);
        /// 任意のスレッドから、準備後に一度だけ呼べる。自分の作業配列・姿勢・成否だけを書き換える。
        void RunPoseEvaluation();
        /// GameThread 専用。Run の完了を同期してから呼び、姿勢の成否を返す。計算不要時にも呼べる。
        [[nodiscard]] bool FinishPoseEvaluation();
        /// 任意のスレッドから呼べる。Begin・Finish と同時には呼ばない。予約は Finish まで保持される。
        [[nodiscard]] bool HasPendingPoseEvaluation() const { return m_PendingClip || m_PendingLocalPose; }
        [[nodiscard]] bool SetPoseBoundsSettings(const Animation::PoseBoundsSettings& settings);
        const Animation::PoseBoundsSettings& GetPoseBoundsSettings() const noexcept { return m_PoseBoundsSettings; }
        uint64_t GetPoseSerial() const { return m_PoseSerial; }
        // 作業配列の再確保を試験・診断するため、姿勢を自動評価せず読み取り専用で返す。dirty は IsPoseCurrent() で確認する。
        const Animation::SkeletalPoseSnapshot& GetPoseSnapshot() const noexcept { return m_Pose; }
        int32_t FindJointIndex(Identity name) const;
        // 自動評価しない。未評価/dirty/無効資産/範囲外はfalseで出力を変更しない。
        [[nodiscard]] bool TryGetJointModelMatrix(uint32_t index, Math::Matrix4x4& outMatrix) const;
        // 自動評価しない。未評価・dirty・無効資産・空パレットはfalseで出力を変更しない。
        // Spanは次の評価や資産の差し替えまで有効。パレットはEntity空間の行ベクトル用行列で、持ち主のワールドを含まない。
        [[nodiscard]] bool TryGetBonePalette(Container::Span<const Math::Matrix4x4>& outPalette) const;
        // Ownerのworldは既存のWorld変換確定境界の値を使い、読み取り時に合成する。
        [[nodiscard]] bool TryGetJointWorldMatrix(uint32_t index, Math::Matrix4x4& outMatrix) const;
        // CreateWorldRowVectorで再構成できる正のscaleのTRSだけを返す。
        // shear/反転/退化はfalse。完全な行列表現には上の行列APIを使う。
        [[nodiscard]] bool TryGetJointWorldTransform(uint32_t index, Math::Transform& outTransform) const;
        // 自動評価せず、骨のscale/shearを捨てOwnerのscaleだけを保持する。
        [[nodiscard]] bool GetSocketWorldTransform(Identity socket, Math::Transform& outTransform) const;

      protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;

        PROPERTY(SkeletalAssetRef, SkeletalAssetPath)
        PROPERTY(TextureAssetRef, MaterialTexture)
        PROPERTY(Container::String, AnimationClipName)
        PROPERTY(bool, bPlaying)
        PROPERTY(bool, bLooping)
        PROPERTY(float, PlaybackRate)
        PROPERTY(float, AnimationTimeSeconds)

        // 可視・影の値は World の木にいる間 ECS の行にあり、無い間は予備の値にある。
        ECS_PROPERTY(Ecs::EcsSkinnedRender, bVisible, bool, bVisible)
        ECS_PROPERTY(Ecs::EcsSkinnedRender, bCastShadow, bool, bCastShadow)

      private:
        void ApplySkeletalAsset(const Container::TSharedPtr<SkeletalAssetResource>& asset);
        void ApplyAnimationClipName();
        void PollAssetBindings();
        // 今の描画 lease の世代の slot 0 の上書きを外す。lease が無ければ何もしない。
        void ClearSlotZeroOverride();
        void ReleaseOwnedMaterial();
        Rendering::SkinnedMeshHandle LoadMeshHandle() const;
        void StoreMeshHandle(Rendering::SkinnedMeshHandle handle);
        // 材質の handle は行が付いている間 ECS の列（EcsSkinnedRender）が正で、無い間は下の予備のメンバが正
        Rendering::MaterialHandle LoadMaterial() const;
        void StoreMaterial(Rendering::MaterialHandle material);
        // アセットの描画用 handle を列（無い間は予備）へ写す。lease の作り直しに追従するため、proxy の構築前にも呼ぶ
        void RefreshMeshHandle();
        // ポーズの版（m_PoseSerial）を列（EcsPoseVersion。行が無い間は何もしない）へ写す
        void StorePoseVersion();

        Container::TSharedPtr<const Rendering::SkinnedMeshAssetLease> GetMaterialBindingLease() const;
        bool HasValidPoseResources() const;
        bool HasCurrentPose() const;
        // GameThread で計算段の作業配列・出力配列の容量を確保する。
        void ReservePoseEvaluationBuffers(size_t jointCount);
        Math::Matrix4x4 BuildOwnerWorldTransform() const;

        Asset::AssetBinding m_SkeletalBinding;
        Asset::AssetBinding m_MaterialTextureBinding;
        Container::TSharedPtr<SkeletalAssetResource> m_SkeletalAsset;
        Container::TSharedPtr<AnimationClipResource> m_SelectedClip;
        Math::Matrix4x4 m_MeshNodeGlobalTransform;
        bool m_bMeshNodeTransformOverridden = false;
        Animation::SkeletalPoseSnapshot m_Pose;
        // 最後に適用した外部姿勢の写し。駆動や骨格の変更、提出の失敗で前の姿勢を失ったときに空にする。
        Animation::LocalPose m_LastAppliedLocalPose;
        Animation::SkeletalPoseContext m_PoseContext;
        Animation::PoseScratch m_PoseScratch;
        Animation::PoseBoundsSettings m_PoseBoundsSettings;
        // 呼び手は資源を Finish の終了まで、外部姿勢を Run の終了まで変更せずに保持する。
        const AnimationClipResource* m_PendingClip = nullptr;
        const Animation::LocalPose* m_PendingLocalPose = nullptr;
        float m_PendingPoseTimeSeconds = 0.0f;
        bool m_bPoseEvaluationSucceeded = false;
        uint64_t m_PoseSerial = 0;
        Container::TWeakPtr<SkinnedMeshResource> m_EvaluatedMesh;
        Container::TWeakPtr<SkeletonResource> m_EvaluatedSkeleton;
        Container::TWeakPtr<AnimationClipResource> m_EvaluatedClip;
        Rendering::SkinnedMeshHandle m_MeshHandle;
        Rendering::MaterialHandle m_Material;
        Rendering::MaterialHandle m_OwnedMaterial;
        float m_ShadingParams[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        float m_Opacity = 1.0f;
        Math::Vector3 m_FurForce{};
        float m_FurWetness = -1.0f;
        uint32_t m_MinLod = 0;
        int32_t m_ForcedLod = -1;
        Skeletal::SkeletalMaterialBindings m_SlotMaterials;
        bool m_bExternalAnimationDriven = false;
        bool m_bPoseDirty = true;
    };
} // namespace NorvesLib::Core::Component
