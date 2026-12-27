// 足音の定義の切り替えと、接地ごとの音の選択・再生を受け持つ。
#pragma once

#include "Asset/AssetBlob.h"
#include "Audio/AudioTypes.h"
#include "Audio/FootstepDefinition.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedSet.h"
#include "Random/Random.h"

namespace NorvesLib::Modules::Audio::Private
{
    class SoundSystem;

    /** 足音の仕組みの実装。モジュールが持ち、SoundSystem を借りる。GameThread 専用。 */
    class FootstepSystemImpl final : public IFootstepSystem, private IFootstepSoundLookup
    {
    public:
        explicit FootstepSystemImpl(Random::Generator generator);
        /** 鳴らす先と定義の引き先を借りる。nullptr で外す。 */
        void SetSoundSystem(SoundSystem* soundSystem);
        /** 保留の足音定義を適用し、音の定義に変更があれば候補を作り直す。 */
        void Update(float deltaSeconds);
        /**
         * 音声モジュールの終了時に、借りている SoundSystem、地表の照会元、代替名の供給元を外し、各層の候補と直前のクリップの音声データへの参照を手放す。
         * 足音の定義と診断は保持する。
         */
        void Shutdown();

        AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, FootstepReloadReport& outReport) override;
        void SetSurfaceQuery(ISurfaceQuery* query) override;
        void SetSurfaceFallback(IFootstepSurfaceFallback* fallback) override;
        AudioResult SubmitFootfall(const FootfallEvent& event) override;
        [[nodiscard]] bool HasActiveDefinition() const override;
        [[nodiscard]] FootstepRuntimeDiagnostics GetDiagnostics() const override;

    private:
        struct Bag
        {
            Core::Container::VariableArray<size_t> Order;
            Core::Container::VariableArray<uint8_t> Tried; ///< 今の読み位置で拒否された候補の印(候補の番号で引く)。
            size_t Cursor = 0;
            size_t Last = SIZE_MAX;
            uint32_t Refusals = 0; ///< 読み位置の候補が続けて再生できなかった回数。

            void Reset(size_t count, size_t last);
            [[nodiscard]] size_t Peek(Random::Generator& generator);
            void Commit();
            void Refuse(Random::Generator& generator);
        };

        struct ClipCandidate
        {
            SoundId Sound;
            uint32_t ClipIndex;
        };

        /** 再生に成功した時点のクリップの写し。元のクリップが Unload されても候補との照合に使える。 */
        struct PlayedClip
        {
            Core::Asset::AssetBlob Payload;
            AudioPcmFormat Format;
            uint64_t FrameCount = 0;
            bool bStream = false;

            [[nodiscard]] static PlayedClip FromClip(const SoundClip& clip);
            [[nodiscard]] bool HasSameContent(const PlayedClip& other) const;
        };

        struct Layer
        {
            Core::Container::VariableArray<ClipCandidate> Candidates;
            Bag Draws;
            PlayedClip LastPlayed; ///< 直前に再生できたクリップの写し。候補を作り直すときに中身で照合する。
            bool bHasSources = false; ///< 足音の定義がこの層に音を一つ以上挙げている。
        };

        struct EntryLayers
        {
            Layer Dry;
            Layer Wet;
        };

        [[nodiscard]] Layer BuildLayer(const Core::Container::VariableArray<SoundId>& sounds,
                                       PlayedClip lastPlayed) const;
        void ApplyPending();
        void RefreshCandidates();
        [[nodiscard]] FootstepSoundInfo FindSound(SoundId id) const override;
        [[nodiscard]] uint32_t ResolveEntry(Core::Container::StringView gait,
                                            Core::Container::Span<const Core::Container::StringView> surfaces) const;
        void RecordUnresolved(Core::Container::StringView gait, Core::Container::StringView surface);

        SoundSystem* m_SoundSystem = nullptr;
        ISurfaceQuery* m_SurfaceQuery = nullptr;
        IFootstepSurfaceFallback* m_SurfaceFallback = nullptr;
        Core::Container::VariableArray<Core::Container::String> m_FallbackNames;
        Random::Generator m_Generator;
        FootstepDefinition m_Active;
        FootstepDefinition m_Pending;
        bool m_bHasActive = false;
        bool m_bHasPending = false;
        uint64_t m_CandidateVersion = 0;
        bool m_bCandidatesDirty = true;
        Core::Container::VariableArray<EntryLayers> m_EntryLayers;
        Layer m_Splash;
        Core::Container::UnorderedSet<uint64_t> m_WarnedKeys;
        FootstepRuntimeDiagnostics m_Diagnostics;
    };
} // namespace NorvesLib::Modules::Audio::Private
