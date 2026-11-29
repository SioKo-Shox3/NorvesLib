// 四足の聞き手と、ゲームが読み取るカメラ相対のヒントを保持する。
#pragma once

#include "AI/Perception/PerceptionTypes.h"
#include "Container/Span.h"

namespace NorvesLib::Modules::AI
{
    inline constexpr uint32_t kMaxPlayerHintSamples = 3;

    struct PlayerHintListener
    {
        uint64_t ObjectId = 0;
        Core::Scene::ColliderHandle Collider;
        Math::Vector3 EarPosition;
        float HearingSensitivity = 1.0f;
        float SmellSensitivity = 1.0f;
    };

    struct PlayerHintSource
    {
        EHintKind Kind;
        uint64_t SourceId; ///< 持ち主の ObjectId。Entity の無い源は最上位ビットを立て、続く 31 ビットにコライダーの Index、下位 32 ビットに Generation を格納する。
        Math::Vector3 Direction; ///< 世界座標で聞き手から源へ向く水平単位ベクトル。
        float Strength; ///< 上限と段数で丸めた強さ。
    };

    /// GameThread 専用。ゲームが所有し、知覚の処理が借りる。寿命は呼び出し側が保証し、
    /// 破棄の前に SetPlayerHintSink(nullptr) で外す。耳の位置とカメラの基底は毎フレーム渡す。
    class PlayerHintSink
    {
    public:
        void SetListener(const PlayerHintListener& listener);
        void ClearListener();
        const PlayerHintListener* GetListener() const;
        /// 聞き手の登録・解除、または ObjectId・Collider の変更で世代が増える。耳の位置や感度だけの変更では変わらない。
        uint32_t GetListenerGeneration() const { return m_ListenerGeneration; }
        void SetCameraBasis(const Math::Vector3& forward, const Math::Vector3& right);
        /// 強い順の先頭から最大 3 件を写す。方位の分割数が 0 なら連続値を使う。
        void Publish(Core::Container::Span<const PlayerHintSource> sources, uint32_t bearingSectors);
        Core::Container::Span<const HintSample> GetSamples() const;
        /// 聞き手とカメラの基底を保ち、公開中のヒントを消す。
        void Clear();

    private:
        void UpdateBearings();

        PlayerHintListener m_Listener;
        uint32_t m_ListenerGeneration = 0;
        bool m_bHasListener = false;
        Math::Vector3 m_Forward{0.0f, 0.0f, 1.0f};
        Math::Vector3 m_Right{1.0f, 0.0f, 0.0f};
        Math::Vector3 m_Directions[kMaxPlayerHintSamples];
        HintSample m_Samples[kMaxPlayerHintSamples];
        uint32_t m_Count = 0;
        uint32_t m_BearingSectors = 0;
    };
} // namespace NorvesLib::Modules::AI
