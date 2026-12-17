// 姿勢の設定を JSON から読み込み、使えるクリップを要求に近い順に探す。
#include "AI/Behavior/StanceToClipTable.h"

#include "AI/Behavior/BehaviorJson.h"

namespace NorvesLib::Modules::AI
{
    void StanceToClipTable::SetClip(EAnimalStance stance, Core::Identity clip)
    {
        const auto index = static_cast<uint32_t>(stance);
        if (index < kAnimalStanceCount)
        {
            m_Clips[index] = clip;
        }
    }

    EAnimalStance StanceToClipTable::Resolve(EAnimalStance requested, Core::Identity& outClip) const
    {
        return Resolve(requested, outClip, [](Core::Identity) { return true; });
    }

    Core::Container::Span<const EAnimalStance> StanceToClipTable::Candidates(EAnimalStance requested)
    {
        using enum EAnimalStance;
        static constexpr EAnimalStance stand[] = {Stand};
        static constexpr EAnimalStance alert[] = {Alert, Stand};
        static constexpr EAnimalStance sit[] = {Sit, Lie, Stand};
        static constexpr EAnimalStance lie[] = {Lie, Sit, Stand};
        static constexpr EAnimalStance cower[] = {Cower, Lie, Sit, Alert, Stand};
        switch (requested)
        {
        case Stand: return stand;
        case Alert: return alert;
        case Sit:   return sit;
        case Lie:   return lie;
        case Cower: return cower;
        default:    return {};
        }
    }

    bool ParseStancesJson(const Core::JsonValue& stances, const Core::Container::String& path,
                          StanceToClipTable& out, Core::Container::String& error)
    {
        using namespace BehaviorJson;
        StanceToClipTable parsed;
        Core::Container::String machine;
        if (!CheckKeys(stances, path, {"machine", "blendSeconds", "clips"}, error) ||
            !ReadString(stances, "machine", path, machine, false, true, error) ||
            !ReadFloat(stances, "blendSeconds", path, parsed.BlendSeconds, false, 0.0f, 5.0f, error))
        {
            return false;
        }
        parsed.Machine = Core::Identity(machine);

        const auto clips = stances.FindMember("clips");
        const auto clipsPath = Join(path, "clips");
        if (!clips.IsObject())
        {
            return Fail(error, clipsPath, "には姿勢ごとのクリップをオブジェクトで指定してください");
        }
        bool seen[kAnimalStanceCount]{};
        for (size_t i = 0; i < clips.GetObjectSize(); ++i)
        {
            const auto& name = clips.GetMemberName(i);
            EAnimalStance stance;
            if (!TryParseAnimalStance(name, stance))
            {
                return Fail(error, Join(clipsPath, name.c_str()), "は未知の姿勢です");
            }
            const auto index = static_cast<uint32_t>(stance);
            if (seen[index])
            {
                return Fail(error, Join(clipsPath, name.c_str()), "が重複しています");
            }
            seen[index] = true;

            const auto value = clips.GetMemberValue(i);
            if (value.IsNull())
            {
                continue;
            }
            if (!value.IsString() || value.AsString().empty())
            {
                return Fail(error, Join(clipsPath, name.c_str()), "は空でない文字列か null にしてください");
            }
            parsed.SetClip(stance, Core::Identity(value.AsString()));
        }
        out = parsed;
        return true;
    }
} // namespace NorvesLib::Modules::AI
