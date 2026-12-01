#pragma once

#include "Container/VariableArray.h"
#include "Math/Vector2.h"
#include "Math/Vector3.h"
#include "Math/Vector4.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct CameraProxy;
} // namespace NorvesLib::Core::Rendering

namespace NorvesLib::Debug
{
    /// 世界の位置に出す 1 つの文字列
    struct DebugLabel
    {
        /// 終端を含む最大のバイト数。超えた分は UTF-8 の文字の途中で切らないように切り詰める
        static constexpr uint32_t kMaxTextBytes = 64;
        Math::Vector3 Position;
        Math::Vector4 Color;
        char Text[kMaxTextBytes] = {};
    };

    /// 世界の位置に出す文字のキュー（GameThread）。--imgui の起動で Game が受け付けを有効にし、ImGui のモジュールが毎フレーム描いて消す。
    /// 積めるのは「受け付けが有効」かつ「抑止されていない（撮影の起動でない）」間だけ
    class DebugLabelQueue
    {
    public:
        static constexpr uint32_t kMaxLabels = 1024;

        /// 受け付けの切り替え（--imgui の起動の間だけ Game が真にする）。偽にしたら中身も消す
        void SetAccepting(bool bAccepting);
        /// 抑止の切り替え（撮影の起動の間は真。DebugDrawQueue::SetSuppressed が渡す）。真にしたら中身も消す
        void SetSuppressed(bool bSuppressed);
        /// 受け付けが有効で、抑止されていないなら真
        bool IsAccepting() const;

        /// 受け付けていない・抑止中・text が nullptr か空・位置か色が非有限なら false。上限を超えたら警告を 1 回だけ出して false
        bool AddLabel(const Math::Vector3& position, const char* text, const Math::Vector4& color);

        const Core::Container::VariableArray<DebugLabel>& GetLabels() const;
        size_t GetLabelCount() const;

        /// 中身と警告の印を消す
        void Clear();

    private:
        Core::Container::VariableArray<DebugLabel> m_Labels;
        bool m_bAccepting = false;
        bool m_bSuppressed = false;
        bool m_bCapacityWarned = false;
    };

    /// 主カメラで世界座標を画面の画素座標（左上が原点・y は下向き）へ投影する。描画の主カメラと同じ規則で確定してから写す:
    /// - 物理レンズの垂直画角は画面の縦横比で確定する（RenderingCoordinator が主カメラをパケットへ書くときと同じ ResolveCameraLens）
    /// - ビューポートは camera.Viewport（描画の画素。幅か高さが 0 以下なら画面の全体）を renderScale で割って画面の画素へ移す
    /// カメラの後ろ・近い面より手前・ビューポートの外・非有限・画面の大きさか renderScale が 0 以下なら false
    bool ProjectWorldToScreen(const Core::Rendering::CameraProxy& camera, const Math::Vector3& worldPosition,
                              float screenWidth, float screenHeight, float renderScale, Math::Vector2& outScreen);
} // namespace NorvesLib::Debug
