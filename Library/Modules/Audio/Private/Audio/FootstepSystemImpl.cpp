// 接地した地表と歩様から足音を引き、濡れと水深に応じた層をワールド座標で鳴らす。
#include "Audio/FootstepSystemImpl.h"

#include "Audio/AudioClipResource.h"
#include "Audio/SoundSystem.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    using Core::Container::StringView;

    namespace
    {
        constexpr StringView DefaultName("default");
        constexpr size_t kMaxFallbackNames = 8;
        constexpr uint32_t kRefusalLimit = 3;

        bool HasStereoClip(const SoundDefinition& definition)
        {
            return std::any_of(definition.Clips.begin(), definition.Clips.end(), [](const auto& clip) {
                return clip && clip->IsValid() && clip->GetFormat().ChannelCount == 2;
            });
        }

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

        bool HasSameClipContent(const AudioPcmFormat& a, uint64_t leftFrames, Core::Container::Span<const uint8_t> leftBytes,
                                const AudioPcmFormat& b, uint64_t rightFrames, Core::Container::Span<const uint8_t> rightBytes)
        {
            if (a.SampleRate != b.SampleRate || a.ChannelCount != b.ChannelCount ||
                a.BitsPerSample != b.BitsPerSample || a.BlockAlignment != b.BlockAlignment ||
                leftFrames != rightFrames)
            {
                return false;
            }
            return leftBytes.size() == rightBytes.size() &&
                   (leftBytes.data() == rightBytes.data() ||
                    std::memcmp(leftBytes.data(), rightBytes.data(), leftBytes.size()) == 0);
        }

        bool IsSameClip(const AudioClipResource* left, const AudioClipResource* right)
        {
            if (left == right)
            {
                return true;
            }
            if (!left || !right || !left->IsValid() || !right->IsValid())
            {
                return false;
            }
            return HasSameClipContent(left->GetFormat(), left->GetFrameCount(), left->GetPcmBytes(),
                                      right->GetFormat(), right->GetFrameCount(), right->GetPcmBytes());
        }
    } // namespace

    FootstepSystemImpl::FootstepSystemImpl(Random::Generator generator)
        : m_Generator(std::move(generator))
    {
    }

    void FootstepSystemImpl::SetSoundSystem(SoundSystem* soundSystem)
    {
        m_SoundSystem = soundSystem;
        m_bCandidatesDirty = true;
    }

    void FootstepSystemImpl::SetSurfaceQuery(ISurfaceQuery* query)
    {
        m_SurfaceQuery = query;
    }

    void FootstepSystemImpl::SetSurfaceFallback(IFootstepSurfaceFallback* fallback)
    {
        m_SurfaceFallback = fallback;
    }

    void FootstepSystemImpl::Shutdown()
    {
        m_SoundSystem = nullptr;
        m_SurfaceQuery = nullptr;
        m_SurfaceFallback = nullptr;
        m_FallbackNames.clear();
        for (auto& layers : m_EntryLayers)
        {
            layers.Dry = Layer{};
            layers.Wet = Layer{};
        }
        m_Splash = Layer{};
        m_bCandidatesDirty = true;
    }

    FootstepSoundInfo FootstepSystemImpl::FindSound(SoundId id) const
    {
        const auto* definition = m_SoundSystem->FindDefinition(id);
        if (!definition)
        {
            return {};
        }
        return {true, HasStereoClip(*definition)};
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

    void FootstepSystemImpl::Bag::Reset(size_t count, size_t last)
    {
        Order.resize(count);
        Tried.assign(count, 0);
        std::iota(Order.begin(), Order.end(), size_t{0});
        Cursor = count;
        Last = last < count ? last : SIZE_MAX;
        Refusals = 0;
    }

    size_t FootstepSystemImpl::Bag::Peek(Random::Generator& generator)
    {
        if (Cursor >= Order.size())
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
        // 候補が二つ以上なら、有効な読み位置の候補は常に直前に再生できた Last と異なる。
        return Order[Cursor];
    }

    void FootstepSystemImpl::Bag::Commit()
    {
        Last = Order[Cursor];
        ++Cursor;
        Refusals = 0;
        std::fill(Tried.begin(), Tried.end(), 0);
    }

    void FootstepSystemImpl::Bag::Refuse(Random::Generator& generator)
    {
        if (Order.size() < 2 || ++Refusals < kRefusalLimit)
        {
            return;
        }
        Refusals = 0;
        Tried[Order[Cursor]] = 1;
        auto swapAlternative = [&](size_t begin, size_t end, bool untriedOnly) {
            size_t selected = Cursor;
            size_t count = 0;
            for (size_t i = begin; i < end; ++i)
            {
                // 入れ替え可能な候補を数え、各候補を最終的に同じ確率で選ぶ。
                if (Order[i] != Last && (!untriedOnly || Tried[Order[i]] == 0) && RandomIndex(generator, count++) == 0)
                {
                    selected = i;
                }
            }
            if (selected == Cursor)
            {
                return false;
            }
            std::swap(Order[Cursor], Order[selected]);
            return true;
        };
        // 直前に鳴った候補を除き、未試行の候補を巡の残り、読み位置より前の順に探す。
        if (swapAlternative(Cursor + 1, Order.size(), true) || swapAlternative(0, Cursor, true))
        {
            return;
        }
        // 全部試したら印を消し、今拒否された候補にだけ印を付け直して同じ順でもう一巡する。
        std::fill(Tried.begin(), Tried.end(), 0);
        Tried[Order[Cursor]] = 1;
        if (!swapAlternative(Cursor + 1, Order.size(), false))
        {
            swapAlternative(0, Cursor, false);
        }
    }

    FootstepSystemImpl::Layer FootstepSystemImpl::BuildLayer(const Core::Container::VariableArray<SoundId>& sounds,
                                                            PlayedClip lastPlayed) const
    {
        Layer layer;
        Core::Container::VariableArray<const AudioClipResource*> uniqueClips;
        size_t last = SIZE_MAX;
        for (SoundId id : sounds)
        {
            const auto* definition = m_SoundSystem->FindDefinition(id);
            if (!definition || HasStereoClip(*definition))
            {
                LOG_WARNING_F("FOOTSTEP_SOUND_EXCLUDED sound=%s reason=%s 足音の候補から音を外しました",
                              id.ToString().c_str(), definition ? "stereo" : "missing");
                continue;
            }
            for (uint32_t i = 0; i < definition->Clips.size(); ++i)
            {
                const auto* clip = definition->Clips[i].get();
                if (!clip || !clip->IsValid())
                {
                    continue;
                }
                if (std::none_of(uniqueClips.begin(), uniqueClips.end(),
                                 [clip](const auto* seen) { return IsSameClip(clip, seen); }))
                {
                    if (lastPlayed.Pcm.IsValid() && !lastPlayed.Pcm.IsEmpty() &&
                        HasSameClipContent(clip->GetFormat(), clip->GetFrameCount(), clip->GetPcmBytes(),
                                           lastPlayed.Format, lastPlayed.FrameCount, lastPlayed.Pcm.GetSpan()))
                    {
                        last = layer.Candidates.size();
                    }
                    uniqueClips.push_back(clip);
                    layer.Candidates.push_back({id, i});
                }
            }
        }
        layer.Draws.Reset(layer.Candidates.size(), last);
        layer.LastPlayed = std::move(lastPlayed);
        layer.bHasSources = !sounds.empty();
        return layer;
    }

    void FootstepSystemImpl::Update(float)
    {
        if (m_bHasPending)
        {
            ApplyPending();
        }
        RefreshCandidates();
    }

    void FootstepSystemImpl::ApplyPending()
    {
        auto oldIndices = std::move(m_Active.EntryIndexByHash);
        auto oldLayers = std::move(m_EntryLayers);
        auto lastSplash = std::exchange(m_Splash.LastPlayed, PlayedClip{});
        m_Active = std::move(m_Pending);
        m_bHasPending = false;
        m_bHasActive = true;
        m_EntryLayers.resize(m_Active.Entries.size());
        for (const auto& [hash, oldIndex] : oldIndices)
        {
            const auto found = m_Active.EntryIndexByHash.find(hash);
            if (found != m_Active.EntryIndexByHash.end())
            {
                auto& layers = m_EntryLayers[found->second];
                layers.Dry.LastPlayed = std::exchange(oldLayers[oldIndex].Dry.LastPlayed, PlayedClip{});
                layers.Wet.LastPlayed = std::exchange(oldLayers[oldIndex].Wet.LastPlayed, PlayedClip{});
            }
        }
        m_Splash = Layer{.LastPlayed = std::exchange(lastSplash, PlayedClip{})};
        m_bCandidatesDirty = true;
        m_WarnedKeys.clear();
        ++m_Diagnostics.AppliedReloadCount;
    }

    void FootstepSystemImpl::RefreshCandidates()
    {
        if (!m_bHasActive || !m_SoundSystem)
        {
            return;
        }
        const uint64_t version = m_SoundSystem->GetDefinitionVersion();
        if (!m_bCandidatesDirty && version == m_CandidateVersion)
        {
            return;
        }
        for (size_t i = 0; i < m_Active.Entries.size(); ++i)
        {
            auto& layers = m_EntryLayers[i];
            layers.Dry = BuildLayer(m_Active.Entries[i].Dry, std::exchange(layers.Dry.LastPlayed, PlayedClip{}));
            layers.Wet = BuildLayer(m_Active.Entries[i].Wet, std::exchange(layers.Wet.LastPlayed, PlayedClip{}));
        }
        auto lastSplash = std::exchange(m_Splash.LastPlayed, PlayedClip{});
        m_Splash = m_Active.bHasPuddle ? BuildLayer(m_Active.Splash, std::exchange(lastSplash, PlayedClip{}))
                                       : Layer{.LastPlayed = std::exchange(lastSplash, PlayedClip{})};
        m_CandidateVersion = version;
        m_bCandidatesDirty = false;
    }

    uint32_t FootstepSystemImpl::ResolveEntry(StringView gait, Core::Container::Span<const StringView> surfaces) const
    {
        const StringView gaits[] = {gait, DefaultName};
        const int gaitCount = gait == DefaultName ? 1 : 2;
        for (int g = 0; g < gaitCount; ++g)
        {
            for (const StringView surface : surfaces)
            {
                uint64_t hash;
                if (ComputeFootstepKeyHash(gaits[g], surface, hash))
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
        StringView surfaces[kMaxFallbackNames + 2] = {surface};
        size_t surfaceCount = 1;
        if (m_SurfaceFallback && !ground.SurfaceName.empty())
        {
            m_FallbackNames.clear();
            m_SurfaceFallback->AppendFallbackNames(surface, m_FallbackNames);
            for (const StringView name : m_FallbackNames)
            {
                if (name.empty() || name == DefaultName ||
                    std::find(surfaces, surfaces + surfaceCount, name) != surfaces + surfaceCount)
                {
                    continue;
                }
                surfaces[surfaceCount++] = name;
                if (surfaceCount == 1 + kMaxFallbackNames)
                {
                    break;
                }
            }
        }
        if (surface != DefaultName)
        {
            surfaces[surfaceCount++] = DefaultName;
        }
        const uint32_t index = ResolveEntry(gait, {surfaces, surfaceCount});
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

        RefreshCandidates();

        const float intensity = std::clamp(event.Intensity, 0.0f, 1.0f);
        const float volume = m_Active.IntensityVolume.Evaluate(intensity);
        SoundPlayParams params;
        params.PitchSemitones = m_Active.IntensityPitch.Evaluate(intensity);
        params.Spatialization = AudioSpatialization::World3D;
        params.Spatial = {};
        params.OwnerKey = 0;
        params.SourceEntity = event.Entity;

        bool played = false;
        AudioResult result = AudioResult::Success;
        auto playLayer = [&](Layer& layer, float gain) {
            if (!(gain > 0.0f) || !(volume > 0.0f) || !layer.bHasSources)
            {
                return;
            }
            if (layer.Candidates.empty())
            {
                ++m_Diagnostics.PlayFailedCount;
                result = AudioResult::InvalidState;
                return;
            }
            params.Volume = volume * gain;
            const size_t choice = m_Active.bNoRepeat ? layer.Draws.Peek(m_Generator) : RandomIndex(m_Generator, layer.Candidates.size() - 1);
            const auto& candidate = layer.Candidates[choice];
            SoundInstanceHandle handle;
            const AudioResult layerResult = m_SoundSystem->PlayAtClip(candidate.Sound, candidate.ClipIndex, position, params, handle);
            if (layerResult == AudioResult::Success)
            {
                played = true;
                if (m_Active.bNoRepeat)
                {
                    layer.Draws.Commit();
                }
                const auto& clip = m_SoundSystem->FindDefinition(candidate.Sound)->Clips[candidate.ClipIndex];
                layer.LastPlayed = {clip->GetPcmBlob(), clip->GetFormat(), clip->GetFrameCount()};
            }
            else
            {
                ++m_Diagnostics.PlayFailedCount;
                result = layerResult;
                if (m_Active.bNoRepeat)
                {
                    layer.Draws.Refuse(m_Generator);
                }
            }
        };

        const float wetness = std::isfinite(ground.Wetness) ? std::clamp(ground.Wetness, 0.0f, 1.0f) : 0.0f;
        const float fraction = entry.Wet.empty() ? 0.0f : LayerFraction(wetness, m_Active.WetBegin, m_Active.WetEnd);
        const float angle = Math::Constants::HALF_PI * fraction;
        const float dryGain = fraction >= 1.0f ? 0.0f : std::cos(angle);
        const float wetGain = (fraction <= 0.0f || fraction >= 1.0f) ? fraction : std::sin(angle);
        playLayer(m_EntryLayers[index].Dry, dryGain);
        playLayer(m_EntryLayers[index].Wet, wetGain);
        if (m_Active.bHasPuddle)
        {
            const float depth = std::isfinite(ground.PuddleDepth) ? std::max(0.0f, ground.PuddleDepth) : 0.0f;
            playLayer(m_Splash, LayerFraction(depth, m_Active.PuddleBeginDepth, m_Active.PuddleFullDepth));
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
