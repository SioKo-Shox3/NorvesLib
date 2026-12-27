// 行動の状態と遷移を JSON から読み、各段の中で状態名を添字に変換する。
#include "AI/Behavior/BehaviorMachineDefinition.h"

#include "AI/Behavior/BehaviorJson.h"
#include <utility>

namespace NorvesLib::Modules::AI
{
    using Core::Container::String;
    using Core::Container::VariableArray;
    using Core::JsonValue;
    using BehaviorJson::Fail;
    using BehaviorJson::Index;
    using BehaviorJson::Join;
    using BehaviorJson::ReadName;

    namespace
    {
        template<typename State>
        int32_t FindIndex(const VariableArray<State>& states, Core::Identity name)
        {
            for (size_t i = 0; i < states.size(); ++i)
            {
                if (states[i].NameId == name)
                {
                    return static_cast<int32_t>(i);
                }
            }
            return -1;
        }

        template<typename State>
        bool ReadStateIndex(JsonValue object, const char* key, const String& path,
                            const VariableArray<State>& states, uint16_t& out, String& error)
        {
            String name;
            if (!ReadName(object, key, path, name, true, error))
            {
                return false;
            }
            const int32_t index = FindIndex(states, Core::Identity(name));
            if (index < 0)
            {
                error = Join(path, key) + " の状態 " + name + " がありません";
                return false;
            }
            out = static_cast<uint16_t>(index);
            return true;
        }

        template<typename State>
        bool ReadTransitions(JsonValue array, const String& path, const VariableArray<State>& states,
                             VariableArray<BehaviorTransitionDef>& transitions, String& error)
        {
            if (!array.IsValid())
            {
                return true;
            }
            if (!array.IsArray())
            {
                return Fail(error, path, "は配列にしてください");
            }

            transitions.reserve(array.GetArraySize());
            for (size_t i = 0; i < array.GetArraySize(); ++i)
            {
                const auto item = array.GetArrayElement(i);
                const String itemPath = Index(path, i);
                if (!BehaviorJson::CheckKeys(item, itemPath, {"from", "to", "when"}, error))
                {
                    return false;
                }

                BehaviorTransitionDef transition;
                if (item.FindMember("from").AsString() != "*" &&
                    !ReadStateIndex(item, "from", itemPath, states, transition.From, error))
                {
                    return false;
                }
                if (!ReadStateIndex(item, "to", itemPath, states, transition.To, error))
                {
                    return false;
                }
                if (transition.From == transition.To)
                {
                    return Fail(error, Join(itemPath, "to"), "には from と異なる状態を指定してください");
                }

                const auto when = item.FindMember("when");
                const String whenPath = Join(itemPath, "when");
                if (!when.IsValid())
                {
                    return Fail(error, whenPath, "がありません");
                }
                if (!BehaviorPredicate::Parse(when, whenPath, transition.When, error))
                {
                    return false;
                }
                transitions.push_back(std::move(transition));
            }
            return true;
        }

        /// 子の状態と、子を持たずに行動する親は同じ形式で読む。
        template<typename State>
        bool ReadLeaf(JsonValue object, const String& path, State& state, String& error)
        {
            String behavior;
            String target;
            if (!BehaviorJson::CheckKeys(object, path, {"name", "behavior", "target"}, error) ||
                !ReadName(object, "name", path, state.Name, true, error) ||
                !ReadName(object, "behavior", path, behavior, true, error) ||
                !ReadName(object, "target", path, target, false, error))
            {
                return false;
            }
            state.Behavior = Core::Identity(behavior);
            state.TargetSlot = Core::Identity(target);
            return true;
        }

        template<typename State, typename Reader>
        bool ReadLevel(JsonValue object, const char* key, const String& path, VariableArray<State>& states,
                       uint16_t& initial, VariableArray<BehaviorTransitionDef>& transitions, Reader readState,
                       String& error)
        {
            const auto array = object.FindMember(key);
            const String arrayPath = Join(path, key);
            if (!array.IsValid())
            {
                return Fail(error, arrayPath, "がありません");
            }
            const size_t count = array.GetArraySize();
            if (!array.IsArray() || count == 0 || count > kMaxBehaviorStatesPerLevel)
            {
                return Fail(error, arrayPath, "には状態を 1～16 個含む配列を指定してください");
            }

            states.reserve(count);
            for (size_t i = 0; i < count; ++i)
            {
                State state;
                const String statePath = Index(arrayPath, i);
                if (!readState(array.GetArrayElement(i), statePath, state, error))
                {
                    return false;
                }
                state.NameId = Core::Identity(state.Name);
                if (FindIndex(states, state.NameId) >= 0)
                {
                    return Fail(error, Join(statePath, "name"), "が同じ段のほかの状態名と重複しています");
                }
                states.push_back(std::move(state));
            }

            // 後に書かれた状態も参照できるように、この段の名前が出そろってから添字を決める。
            return ReadStateIndex(object, "initial", path, states, initial, error) &&
                   ReadTransitions(object.FindMember("transitions"), Join(path, "transitions"), states,
                                   transitions, error);
        }

        bool ReadParent(JsonValue object, const String& path, BehaviorParentDef& parent, String& error)
        {
            if (!object.HasMember("children"))
            {
                return ReadLeaf(object, path, parent, error);
            }
            if (object.HasMember("behavior"))
            {
                return Fail(error, Join(path, "behavior"), "は children と同時に指定できません");
            }
            if (!BehaviorJson::CheckKeys(object, path, {"name", "children", "initial", "transitions"}, error) ||
                !ReadName(object, "name", path, parent.Name, true, error))
            {
                return false;
            }
            return ReadLevel(object, "children", path, parent.Children, parent.InitialChild, parent.Transitions,
                             ReadLeaf<BehaviorLeafDef>, error);
        }
    } // namespace

    int32_t BehaviorMachineDefinition::FindState(Core::Identity name) const
    {
        return FindIndex(States, name);
    }

    int32_t BehaviorMachineDefinition::FindChild(uint16_t parent, Core::Identity name) const
    {
        return parent < States.size() ? FindIndex(States[parent].Children, name) : -1;
    }

    bool ParseBehaviorMachineJson(Core::Container::Span<const uint8_t> json, BehaviorMachineDefinition& out,
                                  String& error)
    {
        Core::JsonDocument document;
        if (!BehaviorJson::ParseDocument(json, document, error))
        {
            return false;
        }

        const auto root = document.GetRoot();
        String schema;
        if (!BehaviorJson::CheckKeys(root, "", {"schema", "initial", "states", "transitions"}, error) ||
            !BehaviorJson::ReadString(root, "schema", "", schema, true, false, error))
        {
            return false;
        }
        if (schema != "ai.behavior-machine.v1")
        {
            return Fail(error, "schema", "には ai.behavior-machine.v1 を指定してください");
        }

        BehaviorMachineDefinition parsed;
        if (!ReadLevel(root, "states", "", parsed.States, parsed.InitialState, parsed.Transitions, ReadParent, error))
        {
            return false;
        }
        out = std::move(parsed);
        return true;
    }
} // namespace NorvesLib::Modules::AI
