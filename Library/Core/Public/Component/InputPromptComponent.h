// アクションの割当と最後に使った入力装置に合わせて、板とラベルを表示する。
#pragma once

#include "Component/BoardComponent.h"
#include "Input/InputGlyphResolver.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class StringTable;
    namespace Input { class InputSystem; }
}

namespace NorvesLib::Core::Component
{
    class TextComponent;

    class InputPromptComponent : public BoardComponent
    {
        REFLECTION_CLASS(InputPromptComponent, BoardComponent)

    public:
        InputPromptComponent();
        explicit InputPromptComponent(const FieldInitializer* initializer);
        explicit InputPromptComponent(const IUnknown* sourceObject);
        ~InputPromptComponent() override;
        void Finalize() override;

        /// GameThread 専用。入力と解決器はこのコンポーネントより長く生存させる。
        /// 割当の変更は解決器の通知で自動的に反映する。input に nullptr を渡すと購読を外す。
        void BindInput(Input::InputSystem* input, Input::InputGlyphResolver* resolver);
        void SetAction(Identity context, Identity action);
        /// 同じ World の Entity が所有するラベルを指定する。World::CreateComponent の戻り値をそのまま渡せる。
        /// 段の最中に作った Entity のラベルは、その Initialize() で登録した場合も、
        /// ECS の行ができるまで ObjectId または ComponentId で World の木から引く。
        /// 所有権は Entity に残り、先に破棄されたラベルには書き込まない。nullptr で外す。
        void SetLabelComponent(TextComponent* label);
        /// 未割当の訳を引く文字列表を借りる。使用中は生存させること。
        void SetStringTable(const StringTable* table);
        /// グリフ表の中身や表示言語を変えた後に呼ぶ。
        void RefreshPrompt();

        Input::EInputDeviceKind GetDeviceKind() const { return m_DeviceKind; }
        /// 結果の Glyph は、グリフ表が変更または破棄されるまで有効。
        const Input::InputGlyphRef& GetCurrentGlyph() const { return m_CurrentGlyph; }
        bool BuildBoardProxy(Rendering::BoardProxy& outProxy,
                             const Rendering::MaterialResources* materials = nullptr) const override;

    private:
        void UnsubscribeInput();
        void OnActiveDeviceKindChanged(Input::EInputDeviceKind kind);
        void OnBindingsChanged();
        TextComponent* FindLabelComponent();
        Container::StringView GetLabelText() const;

        Input::InputSystem* m_Input = nullptr;
        Input::InputGlyphResolver* m_Resolver = nullptr;
        const StringTable* m_StringTable = nullptr;
        EntityHandle m_LabelEntity;
        uint64_t m_LabelObjectId = 0;
        uint64_t m_LabelComponentId = 0;
        Identity m_Context;
        Identity m_Action;
        Input::EInputDeviceKind m_DeviceKind = Input::EInputDeviceKind::KeyboardMouse;
        Input::InputGlyphRef m_CurrentGlyph;
    };
}
