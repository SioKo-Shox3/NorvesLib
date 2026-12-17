// AngelScript からカットシーンの再生を要求し、枠番号と世代で再生状態を照会する。
#include "Cinematic/CutsceneScriptBindings.h"

#include "Cinematic/CutscenePlaybackRegistry.h"
#include "Cinematic/ICinematicModule.h"
#include "Container/String.h"
#include "Container/StringBuilder.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeRegistry.h"
#include "GameMode/GameModeStateMachine.h"
#include "GameMode/IGameModeController.h"
#include "Logging/LogMacros.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Text/IdentityPool.h"

#include <new>
#include <string>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        struct ScriptCutsceneHandle
        {
            uint32_t Slot;
            uint32_t Generation;
        };

        CutsceneScriptBindingState& GetState(asIScriptGeneric& call)
        {
            return *static_cast<CutsceneScriptBindingState*>(call.GetAuxiliary());
        }

        CutscenePlaybackHandle ReadHandle(asIScriptGeneric& call)
        {
            const auto& handle = *static_cast<const ScriptCutsceneHandle*>(call.GetObject());
            return {handle.Slot, handle.Generation};
        }

        void ConstructCutsceneHandle(void* address)
        {
            new (address) ScriptCutsceneHandle{UINT32_MAX, 0};
        }

        void IsValid(asIScriptGeneric* call)
        {
            const auto* registry = GetState(*call).Registry;
            call->SetReturnByte(registry && registry->IsValid(ReadHandle(*call)));
        }

        void IsPlaying(asIScriptGeneric* call)
        {
            const auto* registry = GetState(*call).Registry;
            call->SetReturnByte(registry && registry->IsPlaying(ReadHandle(*call)));
        }

        void IsFinished(asIScriptGeneric* call)
        {
            const auto* registry = GetState(*call).Registry;
            call->SetReturnByte(registry && registry->IsFinished(ReadHandle(*call)));
        }

        void Skip(asIScriptGeneric* call)
        {
            auto* registry = GetState(*call).Registry;
            call->SetReturnByte(registry && registry->Skip(ReadHandle(*call)));
        }

        Core::GameMode::GameModeRegistry::Creator MakeScriptPushCreator(
            Core::GameMode::GameModeRegistry* registry, Core::GameMode::GameModeId modeId)
        {
            return [registry, modeId](const Core::GameMode::GameModeParams& params)
                -> Core::Container::TUniquePtr<Core::GameMode::IGameMode>
            {
                auto mode = registry->Create(modeId, params);
                if (mode)
                {
                    return mode;
                }

                // 登録簿はモジュールより長く残るため、生成に失敗した時点で再生表を取得する。
                if (auto* module = FindCinematicModule(Core::Module::GetModuleRegistry()))
                {
                    module->GetCutscenePlayback().Cancel({params.CutscenePlaybackSlot, params.CutscenePlaybackGeneration});
                }
                return nullptr;
            };
        }

        Core::GameMode::GameModeId RegisterScriptPushMode(
            Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId modeId)
        {
            Core::Container::String baseName(modeId.GetView());
            baseName += ".ScriptCutscenePush";
            Core::GameMode::GameModeId pushModeId(baseName);
            for (unsigned int suffix = 1; registry.Contains(pushModeId); ++suffix)
            {
                Core::Container::StringBuilder name(baseName);
                name.AppendFormat(".%u", suffix);
                pushModeId = Core::Identity(name.ToString());
            }

            registry.Register(pushModeId, MakeScriptPushCreator(&registry, modeId));
            return pushModeId;
        }

        Core::GameMode::GameModeId GetOrRegisterScriptPushModeId(
            CutsceneScriptBindingState& state, Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId modeId)
        {
            for (auto& entry : state.PushModeRegistrations)
            {
                if (entry.Registry == &registry && entry.ModeId == modeId)
                {
                    if (!registry.Contains(entry.PushModeId))
                    {
                        entry.PushModeId = RegisterScriptPushMode(registry, modeId);
                    }
                    return entry.PushModeId;
                }
            }

            const auto pushModeId = RegisterScriptPushMode(registry, modeId);
            state.PushModeRegistrations.push_back({&registry, modeId, pushModeId});
            return pushModeId;
        }

        CutscenePlaybackHandle RequestPlayback(CutsceneScriptBindingState& state, const Core::Identity& id)
        {
            if (!state.Registry || !state.Engine)
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=unavailable 再生表またはエンジンを利用できません。");
                return {};
            }

            Core::GameMode::GameModeId modeId;
            if (!state.Registry->TryGetGameModeId(modeId))
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=missing_mode カットシーンのゲームモードが登録されていません。");
                return {};
            }

            // 遷移を要求できることを確認してから、再生表に開始待ちの枠を確保する。
            auto* controller = dynamic_cast<Core::GameMode::IGameModeController*>(state.Engine->GetGameModeStateMachine());
            if (!controller)
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=missing_controller ゲームモードの遷移を要求できません。");
                return {};
            }

            auto pushModeId = modeId;
            if (auto* stateMachine = dynamic_cast<Core::GameMode::GameModeStateMachine*>(state.Engine->GetGameModeStateMachine()))
            {
                pushModeId = GetOrRegisterScriptPushModeId(state, stateMachine->Registry(), modeId);
            }

            const auto handle = state.Registry->Request(id);
            if (!handle.IsValid())
            {
                return {};
            }

            Core::GameMode::GameModeParams params;
            params.CutsceneId = id;
            params.CutscenePlaybackSlot = handle.Slot;
            params.CutscenePlaybackGeneration = handle.Generation;
            controller->RequestPush(pushModeId, params);
            return handle;
        }

        void ReturnHandle(asIScriptGeneric& call, CutscenePlaybackHandle handle)
        {
            new (call.GetAddressOfReturnLocation()) ScriptCutsceneHandle{handle.Slot, handle.Generation};
        }

        void PlayById(asIScriptGeneric* call)
        {
            const auto hash = call->GetArgQWord(0);
            const auto id = Core::IdentityPool::Get().GetIdentity(hash);
            if (!id.IsValid())
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=unknown_id id=%llu 指定のハッシュに対応する台本名が見つかりません。",
                                   static_cast<unsigned long long>(hash));
                ReturnHandle(*call, {});
                return;
            }
            ReturnHandle(*call, RequestPlayback(GetState(*call), id));
        }

        void PlayByName(asIScriptGeneric* call)
        {
            const auto& name = *static_cast<const std::string*>(call->GetArgObject(0));
            if (name.empty())
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=empty_name 台本名が空です。");
                ReturnHandle(*call, {});
                return;
            }
            const Core::Identity id{Core::Container::StringView(name)};
            ReturnHandle(*call, RequestPlayback(GetState(*call), id));
        }
    } // namespace

    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state)
    {
        if (registry.SetDefaultNamespace("") &&
            registry.RegisterObjectType("CutsceneHandle", sizeof(ScriptCutsceneHandle),
                                        asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptCutsceneHandle>()) &&
            registry.RegisterObjectBehaviour("CutsceneHandle", asBEHAVE_CONSTRUCT, "void f()",
                                             asFUNCTION(ConstructCutsceneHandle), asCALL_CDECL_OBJLAST) &&
            registry.RegisterObjectMethod("CutsceneHandle", "bool IsValid() const",
                                          asFUNCTION(IsValid), asCALL_GENERIC, &state) &&
            registry.RegisterObjectMethod("CutsceneHandle", "bool IsPlaying() const",
                                          asFUNCTION(IsPlaying), asCALL_GENERIC, &state) &&
            registry.RegisterObjectMethod("CutsceneHandle", "bool IsFinished() const",
                                          asFUNCTION(IsFinished), asCALL_GENERIC, &state) &&
            registry.RegisterObjectMethod("CutsceneHandle", "bool Skip()",
                                          asFUNCTION(Skip), asCALL_GENERIC, &state))
        {
            registry.RegisterGlobalFunction("CutsceneHandle PlayCutscene(uint64 id)",
                                            asFUNCTION(PlayById), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("CutsceneHandle PlayCutscene(const string &in name)",
                                            asFUNCTION(PlayByName), asCALL_GENERIC, &state);
        }
        registry.SetDefaultNamespace("");
    }
} // namespace NorvesLib::Modules::Cinematic
