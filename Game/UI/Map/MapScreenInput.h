// 地図画面の入力設定と、1 フレーム分のパン・ズーム・マーカー巡回の命令を定義する。
#pragma once

#include "UI/UiInputTypes.h"
#include <cstdint>

namespace NorvesLib::Core::Input
{
    class InputState;
}

namespace NorvesLib::Core::UI
{
    class UiInteraction;
}

namespace Game::UI::Map
{
    struct MapScreenCommands
    {
        double PanXPx = 0.0;        // MapViewState::PanBy に渡す、地図をドラッグした向きの移動量。
        double PanYPx = 0.0;
        double ZoomFactor = 1.0;    // 1 で変化なし。1 より大きいと拡大する。
        double ZoomCenterXPx = 0.0; // ZoomAt の中心。ホイール操作時はポインタ、それ以外は表示域の中心。
        double ZoomCenterYPx = 0.0;
        int32_t CycleSteps = 0;     // +1 で次のマーカー、-1 で前のマーカーへ移る。
        bool bDragging = false;
    };

    struct MapScreenInputSettings
    {
        double KeyPanSpeedPxPerSecond = 640.0;
        double StickPanSpeedPxPerSecond = 960.0;
        float StickDeadzone = 0.2f;
        float TriggerDeadzone = 0.1f;
        double TriggerZoomPerSecond = 3.0; // トリガーを押し切ったときの 1 秒あたりの倍率。
        double KeyZoomPerSecond = 3.0;     // +/- キーを押している間の 1 秒あたりの倍率。
        double WheelZoomStep = 1.25;       // ホイール 1 段あたりの倍率。
    };

    // GameThread 専用。地図画面が値で持つ。
    class MapScreenInput
    {
    public:
        // 画面を開くときにドラッグを止め、すでに押している Q/E で巡回しないようにする。
        void Reset(const NorvesLib::Core::Input::InputState* state);
        // 地図の表示域 mapRectPx に対する 1 フレーム分の入力を読む。state が nullptr ならポインタとホイールだけを扱う。
        MapScreenCommands Update(const NorvesLib::Core::Input::InputState* state,
                                 NorvesLib::Core::UI::UiInteraction& interaction,
                                 NorvesLib::Core::UI::UiWidgetId scrollTargetId,
                                 const NorvesLib::Core::UI::UiRect& mapRectPx, float realDeltaSeconds,
                                 const MapScreenInputSettings& settings);

    private:
        float m_LastPointerX = 0.0f;
        float m_LastPointerY = 0.0f;
        bool m_bPointerDown = false; // 表示域の外で押し始めた場合も、離すまで押下を覚えておく。
        bool m_bDragging = false;
        bool m_bQDown = false;
        bool m_bEDown = false;
    };
}
