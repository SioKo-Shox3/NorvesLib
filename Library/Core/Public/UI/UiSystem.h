// UI の倍率・描画の列・atlas・フェード・HUD をまとめ、毎フレームの一時の板を出す。
#pragma once

#include "Debug/DebugConfig.h"
#include "Input/InputGlyphResolver.h"
#include "UI/UiAtlas.h"
#include "UI/UiDrawList.h"
#include "UI/UiFade.h"
#include "UI/UiFocusNavigator.h"
#include "UI/UiFontService.h"
#include "UI/UiHudChannel.h"
#include "UI/UiInputController.h"
#include "UI/UiInteraction.h"
#include "UI/UiScaleModel.h"
#include "UI/UiScreen.h"
#include "UI/UiScreenStack.h"
#include "UI/UiTextStyles.h"
#include "UI/UiWidgets.h"

namespace NorvesLib::Core::Input
{
    class InputMapper;
    class InputSystem;
}

namespace NorvesLib::Core::UI
{
    struct UiSystemInitDesc
    {
        const Asset::AssetFileReader* Reader = nullptr;
        Rendering::TextureResources* Textures = nullptr;
        StringTable* Strings = nullptr;
        uint32_t ViewportWidth = 0;
        uint32_t ViewportHeight = 0;
        float UserScale = 1.0f;
        Container::AnsiStringView DefaultLanguage = "ja"; ///< 使用言語が未設定のときに読み込む言語。
        Thread::JobSystem* Jobs = nullptr;
        float FontRebuildDebounceSeconds = UiFontService::kDefaultDebounceSeconds;
        /// 文字の焼き直しに使う描画先。省略時はエンジンの描画先を使う。
        /// Textures にはこの描画先の GetRenderResources().Textures() と同じものを渡す。
        Rendering::RenderWorld* RenderWorld = nullptr;
    };

    /// GameThread 専用。Engine::Engine が値として所有し、シングルトンにはしない。
    /// ポーズ中も実時間で更新し、PreUpdate の OnUpdate で積んだ板を同じフレームで Canvas に渡す。
    /// PostUpdate のモジュールの Tick で積んだ板は次のフレームで渡す。
    /// Tick は前フレームの部品に入力を反映し、画面の積みを更新して下から順に OnTick を呼ぶ。
    /// AppendBoardProxies で今フレームの部品登録を確定し、次の入力に使う。
    class UiSystem : private IUiInlineIconSource
    {
    public:
        ~UiSystem() override;

        /// 起動時に同期で各部を読み込む。戻り値は UI の画像 atlas が利用できるかを表す。
        /// 再初期化には前回と同じテクスチャの登録先を渡す。
        bool Initialize(const UiSystemInitDesc& desc);
        /// 描画資源の登録先が生きている間に呼ぶ。
        void Shutdown(Rendering::TextureResources& textures);
        bool IsInitialized() const { return m_bInitialized; }

        /// GameThread 専用。Engine の構築時に入力ルーターとポーズ状態を借用する。
        void AttachServices(Input::InputRouter& router, Engine::SimulationPauseState& pauseState);
        /// GameThread 専用。Engine の破棄時に借用先が生きている間に結線を外す。複数回呼べる。
        void DetachServices();

        /// GameThread 専用。割り当ての変更を通知する解決器を借りる。
        Input::InputGlyphResolver& GetInputGlyphResolver() { return m_GlyphResolver; }
        /// GameThread 専用。入力グリフの表と画像を借りる。
        const Input::InputGlyphSet& GetInputGlyphSet() const { return m_GlyphSet; }
        /// GameThread 専用。次に結線を外すまで入力、文脈、割り当てを借りる。
        void AttachInputGlyphs(Input::InputSystem& input, const Input::InputMapper& mapper,
                               const Input::InputBindingSet* bindings);
        /// GameThread 専用。入力と割り当ての購読を解除する。複数回呼べる。
        void DetachInputGlyphs();
#if NORVES_BUILD_DEVELOPMENT
        /// GameThread 専用。開発時に UI のグリフに使う装置だけを固定する。
        void SetForcedInputDevice(Input::EInputDeviceKind kind);
        /// GameThread 専用。グリフの装置を最後に通知された装置に戻す。
        void ClearForcedInputDevice();
#endif
        /// GameThread 専用。UI のグリフの解決に使う装置を返す。
        Input::EInputDeviceKind GetInlineIconDevice() const;
        /// GameThread 専用。文中のアイコンの解決結果の世代を返す。
        uint64_t GetInlineIconGeneration() const override { return m_InlineIconGeneration; }

        /// 画面の倍率を更新し、上限を掛けない実時間でフェードと HUD を進める。初期化前にも呼べる。
        /// 倍率・言語の変更は UiFontService がデバウンスの後に非同期で焼き直す。
        /// 差し替えまでは Label が旧 atlas を焼いた倍率と現在の倍率の比で拡縮して描く。
        void Tick(float realDeltaSeconds, uint32_t viewportWidth, uint32_t viewportHeight);
        void AppendBoardProxies(Container::VariableArray<Rendering::BoardProxy>& outProxies);

        UiScaleModel& GetScaleModel() { return m_ScaleModel; }
        const UiScaleModel& GetScaleModel() const { return m_ScaleModel; }
        UiDrawList& GetDrawList() { return m_DrawList; }
        const UiAtlas& GetAtlas() const { return m_Atlas; }
        UiTextStyles& GetTextStyles() { return m_TextStyles; }
        UiFontService& GetFontService() { return m_FontService; }
        UiFade& GetFade() { return m_Fade; }
        UiHudChannels& GetHudChannels() { return m_HudChannels; }
        /// GameThread 専用。画面の切り替えを要求するときに画面の積みを借りる。
        UiScreenStack& GetScreenStack() { return m_Screens; }
        /// GameThread 専用。現在の画面を調べるときに画面の積みを借りる。
        const UiScreenStack& GetScreenStack() const { return m_Screens; }
        /// GameThread 専用。HUD や画面の更新で部品を登録するときに操作状態を借りる。
        UiInteraction& GetInteraction() { return m_Interaction; }
        /// GameThread 専用。部品の更新でフォーカスや押下状態を調べるときに借りる。
        const UiInteraction& GetInteraction() const { return m_Interaction; }
        /// GameThread 専用。入力の割り当てやリピート設定を変更するときに借りる。
        UiInputController& GetInputController() { return m_InputController; }
        /// GameThread 専用。画面の更新で直近の入力機器や設定を調べるときに借りる。
        const UiInputController& GetInputController() const { return m_InputController; }
        /// GameThread 専用。方向入力によるフォーカス移動を調整するときに設定を借りる。
        UiFocusNavSettings& GetFocusNavSettings() { return m_NavSettings; }
        UiWidgetContext MakeWidgetContext() { return {m_DrawList, m_ScaleModel, m_Atlas, &m_TextStyles, this}; }
        void SetUserScale(float userScale) { m_ScaleModel.SetUserScale(userScale); }

    private:
        bool ResolveInlineIcon(Container::AnsiStringView action, UiInlineIcon& out) const override;
        void OnActiveDeviceKindChanged(Input::EInputDeviceKind kind);
        void OnBindingsChanged();
        void ApplyInputEvent(const UiInputEvent& event);
        void ApplyAction(UiAction action, Input::InputAction phase);
        const UiFocusable* GetOperableFocus() const;

        struct ScreenTickEntry
        {
            UiScreen* Screen;
            uint32_t Scope;
            bool bAcceptsInput;
        };

        UiScaleModel m_ScaleModel;
        UiDrawList m_DrawList;
        UiAtlas m_Atlas;
        Input::InputGlyphSet m_GlyphSet;
        Input::InputGlyphResolver m_GlyphResolver;
        Input::InputSystem* m_GlyphInput = nullptr;
        const Input::InputMapper* m_GlyphMapper = nullptr;
        const StringTable* m_Strings = nullptr;
        Identity m_GlyphContext;
        uint64_t m_InlineIconGeneration = 0;
        Input::EInputDeviceKind m_ActiveDevice = Input::EInputDeviceKind::KeyboardMouse;
#if NORVES_BUILD_DEVELOPMENT
        Input::EInputDeviceKind m_ForcedDevice = Input::EInputDeviceKind::KeyboardMouse;
        bool m_bForceInputDevice = false;
#endif
        UiTextStyles m_TextStyles;
        UiFontService m_FontService;
        UiFade m_Fade;
        UiHudChannels m_HudChannels;
        UiInteraction m_Interaction;
        UiScreenStack m_Screens;
        Container::VariableArray<ScreenTickEntry> m_TickScreens;
        UiInputController m_InputController;
        UiFocusNavSettings m_NavSettings;
        Container::VariableArray<UiInputEvent> m_InputEvents;
        Container::VariableArray<UiRect> m_WidgetHitRects;
        Container::VariableArray<UiRect> m_ScrollViewRects;
        uint8_t m_RehoverFramesAfterScroll = 0;
        // キーやパッドでフォーカス移動を試みた後は、ホイール後の再判定で hover だけを更新する。
        bool m_bRefocusAfterScroll = false;
        bool m_bInitialized = false;
    };
}
