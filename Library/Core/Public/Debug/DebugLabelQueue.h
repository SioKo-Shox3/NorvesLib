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
    struct ViewportRect;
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

    /// 描画で確定したカメラと、画面の画素に換算したビューポート矩形で世界座標を投影する。
    /// 左上を原点とし、Y は下向き。カメラの後ろ、近い面より手前、矩形の外や不正な入力では false を返す。
    bool ProjectWorldToScreen(const Core::Rendering::CameraProxy& camera, const Math::Vector3& worldPosition,
                              const Core::Rendering::ViewportRect& screenViewport, Math::Vector2& outScreen);
} // namespace NorvesLib::Debug
