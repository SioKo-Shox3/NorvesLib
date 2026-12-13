// UI の倍率・描画の列・atlas・フェード・HUD をまとめ、毎フレームの一時の板を出す。
#pragma once

#include "UI/UiAtlas.h"
#include "UI/UiDrawList.h"
#include "UI/UiFade.h"
#include "UI/UiFontService.h"
#include "UI/UiHudChannel.h"
#include "UI/UiScaleModel.h"
#include "UI/UiTextStyles.h"
#include "UI/UiWidgets.h"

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
    class UiSystem
    {
    public:
        /// 起動時に同期で各部を読み込む。戻り値は UI の画像 atlas が利用できるかを表す。
        /// 再初期化には前回と同じテクスチャの登録先を渡す。
        bool Initialize(const UiSystemInitDesc& desc);
        /// 描画資源の登録先が生きている間に呼ぶ。
        void Shutdown(Rendering::TextureResources& textures);
        bool IsInitialized() const { return m_bInitialized; }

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
        UiWidgetContext MakeWidgetContext() { return {m_DrawList, m_ScaleModel, m_Atlas, &m_TextStyles}; }
        void SetUserScale(float userScale) { m_ScaleModel.SetUserScale(userScale); }

    private:
        UiScaleModel m_ScaleModel;
        UiDrawList m_DrawList;
        UiAtlas m_Atlas;
        UiTextStyles m_TextStyles;
        UiFontService m_FontService;
        UiFade m_Fade;
        UiHudChannels m_HudChannels;
        bool m_bInitialized = false;
    };
}
