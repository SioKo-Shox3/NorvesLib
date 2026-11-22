// 足音の定義の切り替えと、接地ごとの音の選択・再生を受け持つ。
#pragma once

#include "Audio/FootstepDefinition.h"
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
        /** 保留の定義があれば有効へ移し、袋を作り直す。 */
        void Update(float deltaSeconds);

        AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, FootstepReloadReport& outReport) override;
        void SetSurfaceQuery(ISurfaceQuery* query) override;
        AudioResult SubmitFootfall(const FootfallEvent& event) override;
        [[nodiscard]] bool HasActiveDefinition() const override;
        [[nodiscard]] FootstepRuntimeDiagnostics GetDiagnostics() const override;

    private:
        struct Bag
        {
            Core::Container::VariableArray<size_t> Order;
            size_t Cursor = 0;
            size_t Last = SIZE_MAX;

            void Reset(size_t count);
            size_t Draw(Random::Generator& generator);
        };

        struct ClipCandidate
        {
            SoundId Sound;
            uint32_t ClipIndex = UINT32_MAX; ///< 定義が未登録なら再生時に選ぶ。
        };

        struct Layer
        {
            Core::Container::VariableArray<ClipCandidate> Candidates;
            Bag Draws;
        };

        struct EntryLayers
        {
            Layer Dry;
            Layer Wet;
        };

        [[nodiscard]] Layer BuildLayer(const Core::Container::VariableArray<SoundId>& sounds) const;
        [[nodiscard]] FootstepSoundInfo FindSound(SoundId id) const override;
        [[nodiscard]] uint32_t ResolveEntry(Core::Container::StringView gait, Core::Container::StringView surface) const;
        void RecordUnresolved(Core::Container::StringView gait, Core::Container::StringView surface);

        SoundSystem* m_SoundSystem = nullptr;
        ISurfaceQuery* m_SurfaceQuery = nullptr;
        Random::Generator m_Generator;
        FootstepDefinition m_Active;
        FootstepDefinition m_Pending;
        bool m_bHasActive = false;
        bool m_bHasPending = false;
        Core::Container::VariableArray<EntryLayers> m_EntryLayers;
        Layer m_Splash;
        Core::Container::UnorderedSet<uint64_t> m_WarnedKeys;
        FootstepRuntimeDiagnostics m_Diagnostics;
    };
} // namespace NorvesLib::Modules::Audio::Private
