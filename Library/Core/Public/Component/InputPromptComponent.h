// アクションの割当と最後に使った入力装置に合わせて、板とラベルを表示する。
#pragma once

#include "Component/BoardComponent.h"
#include "Input/InputGlyphResolver.h"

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

        /// GameThread 専用。入力、解決器、その解決器が使うグリフ表を借りる。
        /// それぞれこのコンポーネントより長く生存させる。input に nullptr を渡すと購読を外す。
        void BindInput(Input::InputSystem* input, const Input::InputGlyphResolver* resolver,
                       const Input::InputGlyphSet* glyphs);
        void SetAction(Identity context, Identity action);
        void SetLabelComponent(const Container::TSharedPtr<TextComponent>& label);
        /// 未割当の訳を引く文字列表を借りる。使用中は生存させること。
        void SetStringTable(const StringTable* table);
        /// 割当やグリフ表、表示言語を変更した後に現在の表示を更新する。
        void RefreshPrompt();

        Input::EInputDeviceKind GetDeviceKind() const { return m_DeviceKind; }
        /// 結果の Glyph は、グリフ表が変更または破棄されるまで有効。
        const Input::InputGlyphRef& GetCurrentGlyph() const { return m_CurrentGlyph; }
        bool BuildBoardProxy(Rendering::BoardProxy& outProxy,
                             const Rendering::MaterialResources* materials = nullptr) const override;

    private:
        void UnsubscribeInput();
        void OnActiveDeviceKindChanged(Input::EInputDeviceKind kind);
        Container::StringView GetLabelText() const;

        Input::InputSystem* m_Input = nullptr;
        const Input::InputGlyphResolver* m_Resolver = nullptr;
        const Input::InputGlyphSet* m_Glyphs = nullptr;
        const StringTable* m_StringTable = nullptr;
        Container::TWeakPtr<TextComponent> m_Label;
        Identity m_Context;
        Identity m_Action;
        Input::EInputDeviceKind m_DeviceKind = Input::EInputDeviceKind::KeyboardMouse;
        Input::InputGlyphRef m_CurrentGlyph;
    };
}
