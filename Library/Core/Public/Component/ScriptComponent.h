#pragma once

#include "Component/Component.h"
#include "Scripting/ScriptRuntime.h"

namespace NorvesLib::Core
{
    class ScriptRuntime;
    class World;

    namespace Component
    {
        class ScriptComponent final : public Component
        {
            REFLECTION_CLASS(ScriptComponent, Component)

        public:
            ScriptComponent();
            ~ScriptComponent() override;

            void BeginPlay() override;
            void EndPlay() override;
            void Finalize() override;

            /// 毎フレームの本体（非仮想）。World の順序付きの系が主群・優先度・深さ優先の順で呼ぶ
            void TickScript(float deltaTime);

            /// World へ Tick の本体を登録する（ScriptRuntime が World に束ねられたときに呼ぶ）
            static void RegisterTick(World& world);

            /// 固定ステップの段 "FixedTick" で束縛のスクリプトの FixedTick を呼ぶ系の名前
            static constexpr const char* kFixedTickSystemName = "Script.FixedTick";

            /// World の段 "FixedTick" に、束縛のスクリプトの FixedTick を呼ぶ系を 1 度だけ登録する（ScriptRuntime が World に束ねられたときに呼ぶ）。
            /// 段の中は登録の順に走るので、モジュール（物理）の系より前に呼ぶ。登録済みなら何もせず true、段が無い・登録できないなら false
            static bool RegisterFixedTick(World& world);

        protected:
            PROPERTY(Container::String, ScriptPath)
            PROPERTY(Container::String, ScriptClassName)

        private:
            void ReleaseBinding();

            ScriptBindingHandle m_BindingHandle;

            friend class ::NorvesLib::Core::ScriptRuntime;
        };
    } // namespace Component
} // namespace NorvesLib::Core

DECLARE_CLASS_CAST_FLAG(NorvesLib::Core::Component::ScriptComponent, NorvesLib::Core::EClassCastFlags::Component)
