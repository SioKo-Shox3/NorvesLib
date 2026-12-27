// 資産ビューアの再読み込みで使う版、資産名、再生位置と出力の末尾を入力だけから求める。
#include "GameModes/AssetPreview/AssetViewerReloadPlan.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/StringBuilder.h"

#include <algorithm>
#include <cmath>

using NorvesLib::Core::Container::Span;
using NorvesLib::Core::Container::String;
using NorvesLib::Core::Container::StringBuilder;
using NorvesLib::Core::Container::StringView;
using NorvesLib::Core::Container::VariableArray;

namespace Game::GameModes
{
    namespace
    {
        /// 待機状態に戻す。保留中の変更は次の焼き直しを開始した時点で消す。
        AssetViewerReloadAction ReturnToIdle(AssetViewerReloadState& state)
        {
            state.Phase = AssetViewerReloadPhase::Idle;
            return state.bChangePending ? AssetViewerReloadAction::StartCook : AssetViewerReloadAction::None;
        }

        /// UTF-8 の 1 文字のうち、2 バイト目以降に現れるバイトかどうかを返す。
        bool IsUtf8Continuation(uint8_t byte)
        {
            return (byte & 0xC0) == 0x80;
        }
    } // namespace

    AssetViewerReloadAction NotifyAssetViewerSourceChanged(AssetViewerReloadState& state)
    {
        if (state.Phase == AssetViewerReloadPhase::Idle)
        {
            return AssetViewerReloadAction::StartCook;
        }
        state.bChangePending = true;
        return AssetViewerReloadAction::None;
    }

    uint32_t BeginAssetViewerCook(AssetViewerReloadState& state)
    {
        if (state.Phase != AssetViewerReloadPhase::Idle)
        {
            return 0;
        }
        state.Phase = AssetViewerReloadPhase::Cooking;
        state.CandidateVersion = state.DisplayedVersion + 1;
        ++state.AttemptCount;
        state.bChangePending = false;
        return state.CandidateVersion;
    }

    AssetViewerReloadAction FinishAssetViewerCook(AssetViewerReloadState& state, bool bSucceeded)
    {
        if (state.Phase != AssetViewerReloadPhase::Cooking)
        {
            return AssetViewerReloadAction::None;
        }
        if (!bSucceeded)
        {
            return ReturnToIdle(state);
        }
        state.Phase = AssetViewerReloadPhase::Loading;
        return AssetViewerReloadAction::None;
    }

    AssetViewerReloadAction FinishAssetViewerLoad(AssetViewerReloadState& state, bool bSucceeded)
    {
        if (state.Phase != AssetViewerReloadPhase::Loading)
        {
            return AssetViewerReloadAction::None;
        }
        if (bSucceeded)
        {
            state.DisplayedVersion = state.CandidateVersion;
        }
        return ReturnToIdle(state);
    }

    String MakeAssetViewerVersionedPath(StringView name, uint32_t version)
    {
        StringBuilder path("viewer/");
        path.Append(String(name));
        path.AppendFormat("#%u", version);
        return path.ToString();
    }

    String MakeAssetViewerAssetName(size_t index, StringView logicalPath)
    {
        const size_t separator = logicalPath.find_last_of("/\\");
        StringView stem = separator == StringView::npos ? logicalPath : logicalPath.substr(separator + 1);
        const size_t dot = stem.rfind('.');
        if (dot != StringView::npos)
        {
            stem = stem.substr(0, dot);
        }
        if (stem.empty())
        {
            stem = "asset";
        }

        constexpr size_t maxLength = 48;
        StringBuilder name(maxLength);
        name.AppendFormat("a%zu-", index);
        for (const char ch : stem)
        {
            if (name.Length() >= maxLength)
            {
                break;
            }
            // ASCII 以外の文字も 1 文字につき 1 個の下線に置き換える。
            if (IsUtf8Continuation(static_cast<uint8_t>(ch)))
            {
                continue;
            }
            const bool bAllowed = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                  (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
            name.Append(bAllowed ? ch : '_');
        }
        return name.ToString();
    }

    bool ResolveAssetViewerCarriedClip(
        const AssetViewerPlaybackState& state, Span<const String> newClipNames, size_t& outIndex)
    {
        if (!state.bHasClip)
        {
            return false;
        }
        if (state.ClipIndex < newClipNames.size() && newClipNames[state.ClipIndex] == state.ClipName)
        {
            outIndex = state.ClipIndex;
            return true;
        }
        for (size_t i = 0; i < newClipNames.size(); ++i)
        {
            if (newClipNames[i] == state.ClipName)
            {
                outIndex = i;
                return true;
            }
        }
        return false;
    }

    float ClampAssetViewerCarriedTime(float timeSeconds, float durationSeconds, bool bLooping)
    {
        if (!std::isfinite(timeSeconds) || !std::isfinite(durationSeconds) || durationSeconds <= 0.0f)
        {
            return 0.0f;
        }
        if (!bLooping)
        {
            return std::clamp(timeSeconds, 0.0f, durationSeconds);
        }

        float wrapped = std::fmod(timeSeconds, durationSeconds);
        if (wrapped < 0.0f)
        {
            wrapped += durationSeconds;
        }
        // 負の余りがごく小さいと、加算の丸めで終点と同じ値になる。
        return wrapped < durationSeconds ? wrapped : 0.0f;
    }

    void ExtractAssetViewerOutputTail(
        Span<const uint8_t> bytes, size_t maxLines, size_t maxBytes, VariableArray<String>& outLines)
    {
        outLines.clear();
        if (bytes.empty() || maxLines == 0 || maxBytes == 0)
        {
            return;
        }

        const size_t first = bytes.size() > maxBytes ? bytes.size() - maxBytes : 0;
        size_t end = bytes.size();
        while (outLines.size() < maxLines)
        {
            size_t start = end;
            while (start > first && bytes[start - 1] != '\n')
            {
                --start;
            }
            // 境界の直前が改行なら、範囲の先頭から始まる行も丸ごと残せる。
            if (start == first && first > 0 && bytes[first - 1] != '\n')
            {
                break;
            }
            if (end > start && bytes[end - 1] == '\r')
            {
                --end;
            }
            size_t text = start;
            while (text < end && IsUtf8Continuation(bytes[text]))
            {
                ++text;
            }
            if (text < end || !outLines.empty())
            {
                outLines.emplace_back(StringView(reinterpret_cast<const char*>(bytes.data() + text), end - text));
            }
            if (start == first)
            {
                break;
            }
            end = start - 1;
        }
        std::reverse(outLines.begin(), outLines.end());
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
