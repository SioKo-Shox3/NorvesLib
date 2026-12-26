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

        // 登録番号は移動先に引き継ぎ、複製先では 0 にする。
        // 登録簿から取り出した複製を登録し直しても、元の登録と区別できるようにする。
        struct ScriptPushToken
        {
            uint64_t Value = 0;

            ScriptPushToken() = default;
            explicit ScriptPushToken(uint64_t value) noexcept : Value(value) {}
            ScriptPushToken(const ScriptPushToken&) noexcept {}

            ScriptPushToken& operator=(const ScriptPushToken& other) noexcept
            {
                if (this != &other)
                {
                    Value = 0;
                }
                return *this;
            }

            ScriptPushToken(ScriptPushToken&& other) noexcept : Value(other.Value)
            {
                other.Value = 0;
            }

            ScriptPushToken& operator=(ScriptPushToken&& other) noexcept
            {
                if (this != &other)
                {
                    Value = other.Value;
                    other.Value = 0;
                }
                return *this;
            }
        };

        struct ScriptPushCreator
        {
            Core::GameMode::GameModeRegistry* Registry;
            Core::GameMode::GameModeId ModeId;
            // モジュールの破棄後も登録が残るため、持ち主のアドレスは照合にだけ使う。
            const CutsceneScriptBindingState* Owner;
            ScriptPushToken Token;

            Core::Container::TUniquePtr<Core::GameMode::IGameMode> operator()(const Core::GameMode::GameModeParams& params) const
            {
                const CutscenePlaybackHandle request{params.CutscenePlaybackSlot, params.CutscenePlaybackGeneration};
                if (auto* module = FindCinematicModule(Core::Module::GetModuleRegistry());
                    module && request.IsValid() && !module->GetCutscenePlayback().IsPlaying(request))
                {
                    return nullptr;
                }

                auto mode = Registry->Create(ModeId, params);
                if (mode)
                {
                    return mode;
                }

                // 登録簿はモジュールより長く残るため、生成に失敗した時点で再生表を取得する。
                if (auto* module = FindCinematicModule(Core::Module::GetModuleRegistry()))
                {
                    module->GetCutscenePlayback().Cancel(request);
                }
                return nullptr;
            }
        };

        using PushModeRegistration = CutsceneScriptBindingState::PushModeRegistration;

        bool IsOwnScriptPushCreator(const CutsceneScriptBindingState& state, const Core::GameMode::GameModeRegistry& registry,
                                    const PushModeRegistration& entry)
        {
            const auto* creator = registry.FindCreator(entry.PushModeId);
            const auto* push = creator ? creator->target<ScriptPushCreator>() : nullptr;
            return push && push->Owner == &state && push->Token.Value == entry.Token &&
                   push->Registry == &registry && push->ModeId == entry.ModeId;
        }

        PushModeRegistration RegisterScriptPushMode(
            CutsceneScriptBindingState& state, Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId modeId)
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

            const uint64_t token = state.NextPushToken;
            state.NextPushToken = token == UINT64_MAX ? 1 : token + 1;
            registry.Register(pushModeId, ScriptPushCreator{&registry, modeId, &state, ScriptPushToken{token}});
            return {&registry, modeId, pushModeId, token};
        }

        const PushModeRegistration& GetOrRegisterScriptPushMode(
            CutsceneScriptBindingState& state, Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId modeId)
        {
            for (const auto& entry : state.PushModeRegistrations)
            {
                if (entry.Registry == &registry && entry.ModeId == modeId)
                {
                    return entry;
                }
            }

            state.PushModeRegistrations.push_back(RegisterScriptPushMode(state, registry, modeId));
            return state.PushModeRegistrations.back();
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
            uint64_t token = 0;
            if (auto* stateMachine = dynamic_cast<Core::GameMode::GameModeStateMachine*>(state.Engine->GetGameModeStateMachine()))
            {
                auto& registry = stateMachine->Registry();
                RefreshScriptPushModes(state, registry);
                const auto& entry = GetOrRegisterScriptPushMode(state, registry, modeId);
                pushModeId = entry.PushModeId;
                token = entry.Token;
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
            if (token != 0)
            {
                if (state.PendingPushes.empty())
                {
                    state.PendingPushes.resize(CutscenePlaybackRegistry::MaxSlots);
                }
                state.PendingPushes[handle.Slot] = {handle, token};
            }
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

    void RefreshScriptPushModes(CutsceneScriptBindingState& state, Core::GameMode::GameModeRegistry& registry)
    {
        for (auto& entry : state.PushModeRegistrations)
        {
            if (entry.Registry != &registry || IsOwnScriptPushCreator(state, registry, entry))
            {
                continue;
            }

            for (auto& pending : state.PendingPushes)
            {
                if (pending.Token == entry.Token)
                {
                    if (state.Registry)
                    {
                        state.Registry->Cancel(pending.Handle);
                    }
                    pending.Token = 0;
                }
            }

            const auto oldId = entry.PushModeId;
            entry = RegisterScriptPushMode(state, registry, entry.ModeId);
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SCRIPT stage=push_mode_overwritten old=%s new=%s 転送用のモード ID が上書きされたか登録が消えたため、登録し直しました。",
                               oldId.ToString().c_str(), entry.PushModeId.ToString().c_str());
        }
    }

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
