// 接地した地表と歩様から足音を引き、濡れと水深に応じた層をワールド座標で鳴らす。
#include "Audio/FootstepSystemImpl.h"

#include "Audio/AudioClipResource.h"
#include "Audio/SoundSystem.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    using Core::Container::StringView;

    namespace
    {
        constexpr StringView DefaultName("default");

        size_t RandomIndex(Random::Generator& generator, size_t last)
        {
            if (last <= INT32_MAX)
            {
                return static_cast<size_t>(generator.GetInt(0, static_cast<int32_t>(last)));
            }
            // GetInt の上限を越える袋でも、範囲外の組だけを引き直して偏りを防ぐ。
            size_t index;
            do
            {
                const size_t high = RandomIndex(generator, last >> 31);
                index = (high << 31) | static_cast<size_t>(generator.GetInt());
            } while (index > last);
            return index;
        }

        float LayerFraction(float value, float begin, float end)
        {
            return std::clamp((value - begin) / (end - begin), 0.0f, 1.0f);
        }
    } // namespace

    FootstepSystemImpl::FootstepSystemImpl(Random::Generator generator)
        : m_Generator(std::move(generator))
    {
    }

    void FootstepSystemImpl::SetSoundSystem(SoundSystem* soundSystem)
    {
        m_SoundSystem = soundSystem;
    }

    void FootstepSystemImpl::SetSurfaceQuery(ISurfaceQuery* query)
    {
        m_SurfaceQuery = query;
    }

    FootstepSoundInfo FootstepSystemImpl::FindSound(SoundId id) const
    {
        const auto* definition = m_SoundSystem->FindDefinition(id);
        if (!definition)
        {
            return {};
        }
        const bool hasStereo = std::any_of(definition->Clips.begin(), definition->Clips.end(), [](const auto& clip) {
            return clip && clip->IsValid() && clip->GetFormat().ChannelCount == 2;
        });
        return {true, hasStereo};
    }

    AudioResult FootstepSystemImpl::Reload(Core::Container::Span<const uint8_t> jsonBytes, FootstepReloadReport& outReport)
    {
        if (!m_SoundSystem)
        {
            outReport = {};
            outReport.Diagnostics.push_back({FootstepRejectReason::NoSoundSystem, {}, "足音の参照を検査するサウンドシステムがありません"});
        }
        else if (ParseFootstepDefinition(jsonBytes, *this, m_Pending, outReport))
        {
            m_bHasPending = true;
            return AudioResult::Success;
        }

        ++m_Diagnostics.RejectedReloadCount;
        LOG_WARNING_F("FOOTSTEP_RELOAD_REJECTED diagnostics=%zu path=%s detail=%s 足音の定義を拒否しました",
                      outReport.Diagnostics.size(), outReport.Diagnostics.front().Path.c_str(),
                      outReport.Diagnostics.front().Detail.c_str());
        return AudioResult::Rejected;
    }

    void FootstepSystemImpl::Bag::Reset(size_t count)
    {
        Order.resize(count);
        std::iota(Order.begin(), Order.end(), size_t{0});
        Cursor = count;
        Last = SIZE_MAX;
    }

    size_t FootstepSystemImpl::Bag::Draw(Random::Generator& generator)
    {
        if (Cursor == Order.size())
        {
            for (size_t count = Order.size(); count > 1; --count)
            {
                std::swap(Order[count - 1], Order[RandomIndex(generator, count - 1)]);
            }
            if (Order.size() > 1 && Order.front() == Last)
            {
                std::swap(Order.front(), Order[1 + RandomIndex(generator, Order.size() - 2)]);
            }
            Cursor = 0;
        }
        Last = Order[Cursor++];
        return Last;
    }

    void FootstepSystemImpl::Update(float)
    {
        if (!m_bHasPending)
        {
            return;
        }
        m_Active = std::move(m_Pending);
        m_bHasPending = false;
        m_bHasActive = true;
        m_EntryBags.clear();
        m_EntryBags.resize(m_Active.Entries.size());
        if (m_Active.bNoRepeat)
        {
            for (size_t i = 0; i < m_Active.Entries.size(); ++i)
            {
                m_EntryBags[i].Dry.Reset(m_Active.Entries[i].Dry.size());
                m_EntryBags[i].Wet.Reset(m_Active.Entries[i].Wet.size());
            }
        }
        m_SplashBag.Reset(m_Active.bNoRepeat ? m_Active.Splash.size() : 0);
        m_WarnedKeys.clear();
        ++m_Diagnostics.AppliedReloadCount;
    }

    uint32_t FootstepSystemImpl::ResolveEntry(StringView gait, StringView surface) const
    {
        const StringView gaits[] = {gait, DefaultName};
        const StringView surfaces[] = {surface, DefaultName};
        const int gaitCount = gait == DefaultName ? 1 : 2;
        const int surfaceCount = surface == DefaultName ? 1 : 2;
        for (int g = 0; g < gaitCount; ++g)
        {
            for (int s = 0; s < surfaceCount; ++s)
            {
                uint64_t hash;
                if (ComputeFootstepKeyHash(gaits[g], surfaces[s], hash))
                {
                    const auto found = m_Active.EntryIndexByHash.find(hash);
                    if (found != m_Active.EntryIndexByHash.end())
                    {
                        return found->second;
                    }
                }
            }
        }
        return UINT32_MAX;
    }

    void FootstepSystemImpl::RecordUnresolved(StringView gait, StringView surface)
    {
        ++m_Diagnostics.UnresolvedCount;
        auto& key = m_Diagnostics.LastUnresolvedKey;
        key = "footstep.";
        key.append(gait.data(), gait.size());
        key += '.';
        key.append(surface.data(), surface.size());
        if (m_WarnedKeys.insert(Core::IdentityHash(key.data(), key.size())).second)
        {
            LOG_WARNING_F("FOOTSTEP_UNRESOLVED key=%s 地表と歩様に対応する足音がありません", key.c_str());
        }
    }

    AudioResult FootstepSystemImpl::SubmitFootfall(const FootfallEvent& event)
    {
        ++m_Diagnostics.SubmittedCount;
        if (!m_bHasActive)
        {
            ++m_Diagnostics.DroppedNoDefinitionCount;
            return AudioResult::InvalidState;
        }
        const auto& position = event.Position;
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
            !std::isfinite(event.Intensity))
        {
            return AudioResult::InvalidState;
        }

        auto ground = m_SurfaceQuery ? m_SurfaceQuery->Query(position) : SurfaceQueryResult{};
        for (char& ch : ground.SurfaceName)
        {
            if (ch >= 'A' && ch <= 'Z')
            {
                ch = static_cast<char>(ch + ('a' - 'A'));
            }
        }
        const StringView surface = ground.SurfaceName.empty() ? DefaultName : StringView(ground.SurfaceName);
        const StringView gait = event.GaitId < m_Active.GaitNames.size() ? StringView(m_Active.GaitNames[event.GaitId]) : DefaultName;
        const uint32_t index = ResolveEntry(gait, surface);
        if (index == UINT32_MAX)
        {
            RecordUnresolved(gait, surface);
            return AudioResult::Rejected;
        }
        const auto& entry = m_Active.Entries[index];
        if (entry.bSilent)
        {
            ++m_Diagnostics.SilencedCount;
            return AudioResult::Success;
        }
        if (!m_SoundSystem)
        {
            return AudioResult::InvalidState;
        }

        const float intensity = std::clamp(event.Intensity, 0.0f, 1.0f);
        const float volume = m_Active.IntensityVolume.Evaluate(intensity);
        SoundPlayParams params;
        params.PitchSemitones = m_Active.IntensityPitch.Evaluate(intensity);
        params.Spatialization = AudioSpatialization::World3D;
        params.Spatial = {};
        params.OwnerKey = 0;

        bool played = false;
        AudioResult result = AudioResult::Success;
        auto playLayer = [&](const Core::Container::VariableArray<SoundId>& sounds, Bag& bag, float gain) {
            params.Volume = volume * gain;
            if (params.Volume <= 1e-4f || sounds.empty())
            {
                return;
            }
            const size_t choice = m_Active.bNoRepeat ? bag.Draw(m_Generator) : RandomIndex(m_Generator, sounds.size() - 1);
            SoundInstanceHandle handle;
            const AudioResult layerResult = m_SoundSystem->PlayAt(sounds[choice], position, params, handle);
            if (layerResult == AudioResult::Success)
            {
                played = true;
            }
            else
            {
                ++m_Diagnostics.PlayFailedCount;
                result = layerResult;
            }
        };

        const float wetness = std::isfinite(ground.Wetness) ? std::clamp(ground.Wetness, 0.0f, 1.0f) : 0.0f;
        const float angle = entry.Wet.empty() ? 0.0f : Math::Constants::HALF_PI * LayerFraction(wetness, m_Active.WetBegin, m_Active.WetEnd);
        playLayer(entry.Dry, m_EntryBags[index].Dry, std::cos(angle));
        playLayer(entry.Wet, m_EntryBags[index].Wet, std::sin(angle));
        if (m_Active.bHasPuddle)
        {
            const float depth = std::isfinite(ground.PuddleDepth) ? std::max(0.0f, ground.PuddleDepth) : 0.0f;
            playLayer(m_Active.Splash, m_SplashBag, LayerFraction(depth, m_Active.PuddleBeginDepth, m_Active.PuddleFullDepth));
        }
        if (played)
        {
            ++m_Diagnostics.PlayedCount;
            return AudioResult::Success;
        }
        return result;
    }

    bool FootstepSystemImpl::HasActiveDefinition() const
    {
        return m_bHasActive;
    }

    FootstepRuntimeDiagnostics FootstepSystemImpl::GetDiagnostics() const
    {
        return m_Diagnostics;
    }
} // namespace NorvesLib::Modules::Audio::Private
