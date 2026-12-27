// カットシーンのタイムラインを編集するための文書・履歴・選択と編集命令を定める。
#pragma once

#include "Cinematic/Timeline.h"
#include "Cinematic/TimelineJson.h"

namespace NorvesLib::Modules::Cinematic
{
    /// キーを編集できるチャンネル。Camera 系はショット内、ほかはトラック内の欄を指す。
    enum class TimelineChannelId : uint8_t
    {
        CameraPosition, CameraRotation, CameraFocalLengthMm, CameraAperture, CameraExposureEV100,
        CameraFocusDistance, CameraLetterbox, CameraFade,
        TransformPosition, TransformRotation, VisibilityKeys,
        EnvSunAltitudeDegrees, EnvSunAzimuthDegrees, EnvFog, PostExposureCompensation,
        EnvTimeOfDayHours, EnvRainIntensity, EnvCloudCover
    };

    /// チャンネルに格納できるキーの値の型。
    enum class TimelineKeyValueType : uint8_t { Float, Vector3, Quaternion, Bool };

    /// 位置は Vector3、回転は Quaternion、可視性は Bool、ほかは Float を返す。
    [[nodiscard]] TimelineKeyValueType GetTimelineChannelValueType(TimelineChannelId channel);
    /// チャンネルが属する Camera・Transform・Visibility・Env・Post のいずれかを返す。
    [[nodiscard]] TimelineTrackKind GetTimelineChannelTrackKind(TimelineChannelId channel);

    /// トラックとチャンネルを指す。ショットの添字は Camera 系でだけ使う。
    struct TimelineChannelRef
    {
        int32_t TrackIndex = -1;
        int32_t ShotIndex = -1;
        TimelineChannelId Channel = TimelineChannelId::TransformPosition;
    };
    /// トラックとチャンネルを比較し、Camera 系ならショットの添字も比較する。
    [[nodiscard]] bool operator==(const TimelineChannelRef& a, const TimelineChannelRef& b);

    /// チャンネル内で一意の tick によってキーを指す。
    struct TimelineKeyRef
    {
        TimelineChannelRef Channel;
        TimelineTick Tick = 0;
    };
    /// 同じチャンネルの同じ tick を指すかを返す。
    [[nodiscard]] bool operator==(const TimelineKeyRef& a, const TimelineKeyRef& b);

    /// キーの値。Type に対応する欄だけを使う。
    struct TimelineKeyValue
    {
        TimelineKeyValueType Type = TimelineKeyValueType::Float;
        float Float = 0.0f;
        Math::Vector3 Vector{0.0f, 0.0f, 0.0f};
        Math::Quaternion Rotation{}; // 既定は単位四元数。
        bool bBool = false;

        /// スカラー値から Float 型のキー値を作る。
        [[nodiscard]] static TimelineKeyValue FromFloat(float value);
        /// 位置から Vector3 型のキー値を作る。
        [[nodiscard]] static TimelineKeyValue FromVector3(const Math::Vector3& value);
        /// 回転から Quaternion 型のキー値を作る。
        [[nodiscard]] static TimelineKeyValue FromQuaternion(const Math::Quaternion& value);
        /// 真偽値から Bool 型のキー値を作る。
        [[nodiscard]] static TimelineKeyValue FromBool(bool value);
    };

    /// キーの値と、そのキーから次のキーへの補間の設定。
    struct TimelineKeyInfo
    {
        TimelineKeyValue Value;
        TimelineInterp Interp = TimelineInterp::Linear;
        TimelineEase Ease = TimelineEase::InOutCubic;
        TimelineBezierHandle TangentIn = TimelineDefaultTangentIn;
        TimelineBezierHandle TangentOut = TimelineDefaultTangentOut;
    };

    /// AddKeys に渡す 1 チャンネル分のキー。
    struct TimelineKeyEdit
    {
        TimelineChannelRef Channel;
        TimelineKeyValue Value;
    };

    /// モデルが保持する履歴の上限と、編集時の時刻の丸め方。
    struct TimelineEditModelSettings
    {
        /// Undo できる世代数。64 は設計上の既定値。0 なら履歴を保持しない。
        uint32_t MaxUndoGenerations = 64;
        /// キーの追加・移動、貼り付けの起点、マーカーの追加をフレーム境界に丸める。
        bool bSnapToFrame = true;
    };

    /// 外部の文書を再読み込みした結果。
    enum class TimelineReloadResult : uint8_t
    {
        Reloaded,         ///< 外部の内容で文書を置き換えた。
        Unchanged,        ///< 正規形式の内容が一致したので履歴と選択を保った。
        KeptUnsavedEdits, ///< 未保存の編集があるので文書を保った。
        Rejected          ///< 読み込みに失敗したので文書を保った。理由は診断に入る。
    };

    /// タイムラインの文書、編集履歴、選択、クリップボードを管理する。
    /// 文書を変える命令は写しを編集し、検証に通って変更があったときだけ確定して true を返す。
    /// 保存した JSON を読み戻せるよう、lint エラーの無い文書にエラーを生じさせる編集は拒む。
    /// エラーのある文書は修正を続けられる。失敗や変更なしでは false を返し、文書・履歴・選択を保つ。
    /// 編集先の tick はスナップ設定に従い、0 以上で IsTimelineTickInRange を満たす。
    /// 選択は保存や履歴の対象に含めない。
    class TimelineEditModel
    {
    public:
        /// 指定の設定で、履歴と選択が空の保存済み文書を作る。
        explicit TimelineEditModel(TimelineEditModelSettings settings = {});

        /// 現在の文書を読み取り専用で参照する。
        [[nodiscard]] const Timeline& GetTimeline() const;
        /// 文書の版。編集の確定・Undo・Redo・文書の置き換え（ResetDocument・LoadFromText・ReloadFrom）
        /// のたびに変わり、版が同じなら文書も同じ。
        [[nodiscard]] uint64_t GetRevision() const;
        /// 文書を保存済みとして置き換え、履歴と選択を消去する。クリップボードは保つ。
        void ResetDocument(Timeline timeline);
        /// JSON を読み、成功時は ResetDocument と同様に置き換える。失敗時は診断を返し文書を保つ。
        [[nodiscard]] bool LoadFromText(const Container::String& text, TimelineDiagnostics& outDiagnostics);
        /// 未保存の編集を優先する。外部 JSON が読めて正規形式が異なる場合だけ文書を置き換える。
        [[nodiscard]] TimelineReloadResult ReloadFrom(const Container::String& text, TimelineDiagnostics& outDiagnostics);
        /// 現在の文書を正規形式の JSON に書き出す。保存状態は変えない。
        [[nodiscard]] bool BuildSaveText(Container::String& outText) const;
        /// 呼び出し側が書き込みに成功した時点の版を保存済みとして記録する。
        void MarkSaved();
        /// 現在の版が保存時の版と異なるかを返す。Undo で保存時点に戻ると偽になる。
        [[nodiscard]] bool IsDirty() const;
        /// 診断を空にして現在の文書を検査し、エラーがなければ真を返す。
        [[nodiscard]] bool Lint(TimelineDiagnostics& outDiagnostics) const;

        /// 現在の編集設定を参照する。
        [[nodiscard]] const TimelineEditModelSettings& GetSettings() const;
        /// 編集時のフレーム境界へのスナップを切り替える。
        void SetSnapToFrame(bool bEnabled);
        /// 1 フレームの tick 数。フレームレートが 0 または 48000 の約数でなければ 1。
        [[nodiscard]] TimelineTick GetTicksPerFrame() const;
        /// スナップが有効なら最近傍のフレーム境界に丸める。中間は正負ともゼロから遠い側を選ぶ。
        /// IsTimelineTickInRange の範囲外の tick はそのまま返す。
        [[nodiscard]] TimelineTick SnapTick(TimelineTick tick) const;

        /// 直前の版に戻せるかを返す。
        [[nodiscard]] bool CanUndo() const;
        /// 取り消した編集をやり直せるかを返す。
        [[nodiscard]] bool CanRedo() const;
        /// 現在の版から Undo できる回数を返す。
        [[nodiscard]] size_t GetUndoCount() const;
        /// 現在の版から Redo できる回数を返す。
        [[nodiscard]] size_t GetRedoCount() const;
        /// 直前の文書と版を復元し、選択を空にする。履歴がなければ false を返す。
        bool Undo();
        /// 取り消した文書と版を復元し、選択を空にする。履歴がなければ false を返す。
        bool Redo();

        /// トラックの種別と添字、Camera 系ではショットの添字も有効かを返す。
        [[nodiscard]] bool HasChannel(const TimelineChannelRef& channel) const;
        /// 指定チャンネルにその tick のキーがあるかを返す。
        [[nodiscard]] bool HasKey(const TimelineKeyRef& key) const;
        /// キーがあれば値を取り出す。見つからなければ出力を保ち false を返す。
        [[nodiscard]] bool TryGetKeyValue(const TimelineKeyRef& key, TimelineKeyValue& outValue) const;
        /// キーの値と補間の設定を取り出す。見つからなければ出力を保ち false を返す。
        [[nodiscard]] bool TryGetKeyInfo(const TimelineKeyRef& key, TimelineKeyInfo& outInfo) const;
        /// 出力を空にしてからキーの tick を昇順に格納する。チャンネルがなければ空のままにする。
        void CollectKeyTicks(const TimelineChannelRef& channel, Container::VariableArray<TimelineTick>& outTicks) const;

        /// 実在するキーを単独選択する。追加モードではそのキーの選択状態を反転する。
        void SelectKey(const TimelineKeyRef& key, bool bAdditive);
        /// 指定キーを選択から外す。
        void DeselectKey(const TimelineKeyRef& key);
        /// 選択を空にする。
        void ClearSelection();
        /// 指定キーが選択されているかを返す。
        [[nodiscard]] bool IsKeySelected(const TimelineKeyRef& key) const;
        /// 現在選択されているキーの一覧を参照する。
        [[nodiscard]] const Container::VariableArray<TimelineKeyRef>& GetSelection() const;

        /// 型が一致する有限値を tick 順に挿入する。環境トラックの新しいキーには段補間を使う。
        /// 同じ tick にキーがあれば補間を保ち、値だけを置き換える。
        /// ピント距離にキーが入ると、ショットのピントモードを None から Keys へ同じ編集で切り替える。
        bool AddKey(const TimelineChannelRef& channel, TimelineTick tick, const TimelineKeyValue& value);
        /// 各チャンネルに AddKey と同じ規則で同じ時刻のキーを追加し、まとめて 1 回の編集として確定する。
        /// 空の一覧、チャンネルの重複、不正な入力、全ての値が変更なしの場合は何も変えず false を返す。
        bool AddKeys(TimelineTick tick, const Container::VariableArray<TimelineKeyEdit>& keys);
        /// AddKeys と同じ規則でキーを書き、同じ編集で指定ショットの LookAt を既定値に戻す。
        /// ピントが Actor か Point なら Actor・Offset・Point を初期化し、距離キーがあれば Keys、なければ None にする。
        /// ショットが存在しない場合や入力が不正な場合は何も変えず false を返す。追跡だけを外した場合も true を返す。
        bool AddShotKeysReleasingTracking(int32_t trackIndex, int32_t shotIndex, TimelineTick tick,
                                          const Container::VariableArray<TimelineKeyEdit>& keys);
        /// 選択キーを移動し、各移動先をスナップする。未選択キーや移動先同士の衝突は全体を拒み、成功時は選択も移す。
        bool MoveKeys(TimelineTick deltaTicks);
        /// 選択キーを削除し、選択を空にする。
        /// ピント距離のキーが無くなると、ショットのピントモードを Keys から None へ同じ編集で切り替える。
        bool DeleteKeys();
        /// 選択キーの補間方式とイージングを設定する。
        bool SetInterp(TimelineInterp interp, TimelineEase ease);
        /// 指定キーの値を、型が一致する有限値に置き換える。
        bool SetValue(const TimelineKeyRef& key, const TimelineKeyValue& value);
        /// 指定キーの Bezier ハンドルを置き換える。両方の座標は有限で、X は 0 以上 1 以下とする。
        bool SetBezierHandles(const TimelineKeyRef& key, TimelineBezierHandle tangentIn, TimelineBezierHandle tangentOut);

        /// トラックを末尾に足す。Transform・Visibility・Animation には定義済みの空でない actor が必要。
        /// ほかの種別では actor を空にする。VideoClip は拒む。
        /// Camera には [0, Duration] のショットを一つ作り、tick 0 に原点の位置と単位四元数の回転を既定の補間で置く。
        bool AddTrack(TimelineTrackKind kind, const Container::String& name, const Container::String& actor = {});
        /// トラックとそのキーの選択を除き、後続トラックの選択の添字を詰める。
        bool RemoveTrack(int32_t trackIndex);
        /// Animation クリップの開始秒・終了秒・速度を設定する。全て有限で、速度は正、開始は 0 以上、
        /// 終了は 0（終端なし）か開始より後とする。
        bool SetClipRange(int32_t trackIndex, int32_t clipIndex, float clipStartSeconds, float clipEndSeconds, float rate);
        /// 空でなく、ルートと全 Control トラックで一意な名前のラベルをルートに足す。
        bool AddMarker(const Container::String& name, TimelineTick tick);

        /// 単一チャンネルの選択キーを相対時刻と補間情報とともにコピーする。複数チャンネルの選択は拒む。
        bool CopySelection();
        /// 貼り付け可能なキーを保持しているかを返す。
        [[nodiscard]] bool HasClipboard() const;
        /// 同じ値型のチャンネルへ SnapTick(tick) を起点に間隔を保って貼る。同時刻のキーは上書きし、貼ったキーを選択する。
        /// ピント距離にキーが入ると、ショットのピントモードを None から Keys へ同じ編集で切り替える。
        bool Paste(const TimelineChannelRef& channel, TimelineTick tick);

    private:
        /// 文書と版を組にして Undo・Redo で復元する。
        struct HistoryEntry
        {
            Timeline Snapshot;
            uint64_t Revision = 0;
        };

        /// コピー元の最初のキーからの tick 差（0 以上）、値と補間を保持する。
        struct ClipboardKey
        {
            TimelineTick Offset = 0;
            TimelineKeyValue Value;
            TimelineInterp Interp = TimelineInterp::Linear;
            TimelineEase Ease = TimelineEase::InOutCubic;
            TimelineBezierHandle TangentIn = TimelineDefaultTangentIn;
            TimelineBezierHandle TangentOut = TimelineDefaultTangentOut;
        };

        /// releaseTrack が負なら追跡を保ち、それ以外は検査済みのショットの追跡を外す。
        bool AddKeysImpl(TimelineTick tick, const Container::VariableArray<TimelineKeyEdit>& keys,
                         int32_t releaseTrack, int32_t releaseShot);
        /// 保存した JSON を読み戻せるよう、編集後だけに lint エラーがある場合は確定せず false を返す。
        /// 確定時は編集前の版を上限まで履歴に残し、Redo を空にして新しい版を発行し true を返す。
        [[nodiscard]] bool CommitEdit(Timeline edited);
        /// 現在の文書に存在しなくなったキーを選択から外す。
        void PruneSelection();

        TimelineEditModelSettings m_Settings;
        Timeline m_Timeline;
        Container::Deque<HistoryEntry> m_UndoHistory;         // 末尾が直前の版。
        Container::VariableArray<HistoryEntry> m_RedoHistory; // 末尾が次にやり直せる版。
        uint64_t m_Revision = 0;
        uint64_t m_SavedRevision = 0;
        uint64_t m_NextRevision = 1; // Undo や Redo でも巻き戻さない。
        Container::VariableArray<TimelineKeyRef> m_Selection;
        Container::VariableArray<ClipboardKey> m_Clipboard;
        TimelineKeyValueType m_ClipboardType = TimelineKeyValueType::Float;
        bool m_bHasClipboard = false;
    };
} // namespace NorvesLib::Modules::Cinematic
