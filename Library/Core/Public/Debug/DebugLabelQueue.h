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

    /// 世界の位置に出す文字のキュー（GameThread）。ImGui のモジュールが受け付けを有効にし、毎フレーム描いて消す
    class DebugLabelQueue
    {
    public:
        static constexpr uint32_t kMaxLabels = 1024;

        /// 受け付けの切り替え（--imgui で ImGui のモジュールが動いている間だけ真）。偽にしたら中身も消す
        void SetAccepting(bool bAccepting);
        bool IsAccepting() const;

        /// 受け付けていない・text が nullptr か空・位置か色が非有限なら false。上限を超えたら警告を 1 回だけ出して false
        bool AddLabel(const Math::Vector3& position, const char* text, const Math::Vector4& color);

        const Core::Container::VariableArray<DebugLabel>& GetLabels() const;
        size_t GetLabelCount() const;

        /// 中身と警告の印を消す
        void Clear();

    private:
        Core::Container::VariableArray<DebugLabel> m_Labels;
        bool m_bAccepting = false;
        bool m_bCapacityWarned = false;
    };

    /// カメラで世界座標を画面の画素座標（左上が原点・y は下向き）へ投影する。
    /// カメラの後ろ・近い面より手前・画面の外・非有限・画面の大きさが 0 以下なら false
    bool ProjectWorldToScreen(const Core::Rendering::CameraProxy& camera, const Math::Vector3& worldPosition,
                              float screenWidth, float screenHeight, Math::Vector2& outScreen);
} // namespace NorvesLib::Debug
