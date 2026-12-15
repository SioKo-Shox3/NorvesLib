// 所有する動物の感覚と知覚の更新頻度を設定する。
#pragma once

#include "Component/Component.h"
#include "Container/String.h"

namespace NorvesLib::Modules::AI
{
    struct PerceptionMemory;

    namespace Perception
    {
        class PerceptionService;
    }

    class PerceiverComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(PerceiverComponent, Core::Component::Component)

    public:
        PerceiverComponent();
        ~PerceiverComponent() override;
        PerceiverComponent(const PerceiverComponent&) = delete;
        PerceiverComponent& operator=(const PerceiverComponent&) = delete;

        /// アーキタイプの論理パス。空でなければ perception.eyeHeight を EyeHeight の初期値に使う。
        PROPERTY(Core::Container::String, ArchetypePath)
        /// 所有 Entity の原点からの目の高さ（m）。アーキタイプに指定があればその値、なければ既定の 0.7 m。
        /// パスが変わるまでは、後から書き換えた値をそのまま使う。
        PROPERTY(float, EyeHeight)
        PROPERTY(float, FieldOfViewDegrees) // 視野の全角（度）。
        PROPERTY(float, VisionSensitivity) // 視覚の感度。
        PROPERTY(float, HearingSensitivity) // 聴覚の感度。
        PROPERTY(float, SmellSensitivity) // 嗅覚の感度。
        PROPERTY(float, UpdateHz) // 更新の希望周波数（Hz）。更新周期は調整値の範囲（既定 5〜10 Hz）に収める。

    public:
        void Initialize() override;
        void EndPlay() override;
        void Finalize() override;
        bool IsRegisteredToModule() const { return m_bRegistered; }

        /// 所有 Entity の直近の知覚の記憶を借りる。未登録または初回の更新前は nullptr。次の固定ステップまで有効。
        const PerceptionMemory* GetMemory() const;

    private:
        friend class AIModule;
        friend class Perception::PerceptionService;
        void Unregister();

        bool m_bRegistered = false;
    };
}
