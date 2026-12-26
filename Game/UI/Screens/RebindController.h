// 設定画面で変更できる操作の一覧と、入力の待ち受けから保存までを管理する。
#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Input/GameInputSettings.h"
#include "Input/InputBindingTypes.h"
#include "Text/IdentityPool.h"

namespace Game::UI
{
    struct RebindEntry
    {
        NorvesLib::Core::Identity Action;
        NorvesLib::Core::Identity LabelKey;
        NorvesLib::Core::Input::InputBinding Binding;
        bool bAssigned = false;
    };

    enum class ERebindTickResult : uint8_t
    {
        None,
        Applied,
        Cancelled,
        Failed
    };

    /// GameThread 専用。入力イベントの配送中には Begin と Tick を呼ばない。
    class RebindController
    {
    public:
        RebindController() = default;
        ~RebindController() { Detach(); }
        RebindController(const RebindController&) = delete;
        RebindController& operator=(const RebindController&) = delete;

        /// 設定を Detach まで借り、現在の割り当てを読み込む。
        void Attach(Game::Input::GameInputSettings& settings);
        void Detach();
        void Refresh();
        /// 一覧は次の Refresh または Detach まで有効。
        NorvesLib::Core::Container::Span<const RebindEntry> GetEntries() const { return m_Entries; }

        bool Begin(size_t index);
        bool IsCapturing() const { return m_Request.GetCaptureRequestId() != 0; }
        void Cancel();
        ERebindTickResult Tick();

    private:
        Game::Input::GameInputSettings* m_Settings = nullptr;
        Game::Input::GameInputRebindRequest m_Request;
        NorvesLib::Core::Container::VariableArray<RebindEntry> m_Entries;
    };
} // namespace Game::UI
