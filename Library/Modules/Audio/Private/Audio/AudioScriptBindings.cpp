// AngelScript に SoundHandle と Audio 名前空間の操作を登録する。
#include "Audio/AudioScriptBindings.h"

#include "Audio/ISoundSystem.h"
#include "Scripting/ScriptBindingRegistry.h"

#include <cmath>
#include <cstring>
#include <new>
#include <string>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        struct ScriptSoundHandle
        {
            uint32_t Index;
            uint32_t Generation;
        };

        // Core が登録する Vector3 と同じ順序で成分を受け取る。
        struct ScriptVector3
        {
            float X;
            float Y;
            float Z;
        };
        static_assert(sizeof(ScriptVector3) == sizeof(float) * 3);

        ISoundSystem* GetSoundSystem(asIScriptGeneric& call)
        {
            return static_cast<const AudioScriptBindingState*>(call.GetAuxiliary())->SoundSystem;
        }

        SoundInstanceHandle ReadHandle(const void* object)
        {
            const auto& handle = *static_cast<const ScriptSoundHandle*>(object);
            return SoundInstanceHandle{handle.Index, handle.Generation};
        }

        SoundId FindSoundId(const std::string& name)
        {
            // バンクの読み込みでプールに格納された文字列を参照する。
            const auto id = Core::IdentityPool::Get().GetIdentity(Core::IdentityHash(name.data(), name.size()));
            return id.GetView() == Core::Container::StringView(name.data(), name.size()) ? id : SoundId{};
        }

        SoundInstanceHandle PlaySound(asIScriptGeneric& call, float volume, const Math::Vector3* position)
        {
            ISoundSystem* soundSystem = GetSoundSystem(call);
            if (!soundSystem || !std::isfinite(volume))
            {
                return {};
            }

            const SoundId id = FindSoundId(*static_cast<const std::string*>(call.GetArgObject(0)));
            if (!id.IsValid())
            {
                return {};
            }

            SoundPlayParams params;
            params.Volume = volume;
            SoundInstanceHandle handle;
            AudioResult result;
            if (position)
            {
                params.Spatialization = AudioSpatialization::World3D;
                result = soundSystem->PlayAt(id, *position, params, handle);
            }
            else
            {
                result = soundSystem->PlayGlobal(id, params, handle);
            }
            return result == AudioResult::Success ? handle : SoundInstanceHandle{};
        }

        void ConstructSoundHandle(void* address)
        {
            new (address) ScriptSoundHandle{SoundInstanceHandle::InvalidIndex, 0};
        }

        void SoundHandleIsValid(asIScriptGeneric* call)
        {
            const ISoundSystem* soundSystem = GetSoundSystem(*call);
            // 生存専用の問い合わせがないため、世代を照合し停止要求済みも除外する IsPlaying を使う。
            call->SetReturnByte(soundSystem && soundSystem->IsPlaying(ReadHandle(call->GetObject())));
        }

        void Play(asIScriptGeneric* call)
        {
            const SoundInstanceHandle handle = PlaySound(*call, call->GetArgFloat(1), nullptr);
            new (call->GetAddressOfReturnLocation()) ScriptSoundHandle{handle.Index, handle.Generation};
        }

        void PlayAt(asIScriptGeneric* call)
        {
            ScriptVector3 position;
            std::memcpy(&position, call->GetArgObject(1), sizeof(position));
            const Math::Vector3 worldPosition(position.X, position.Y, position.Z);
            const SoundInstanceHandle handle = PlaySound(*call, call->GetArgFloat(2), &worldPosition);
            new (call->GetAddressOfReturnLocation()) ScriptSoundHandle{handle.Index, handle.Generation};
        }

        void Stop(asIScriptGeneric* call)
        {
            ISoundSystem* soundSystem = GetSoundSystem(*call);
            const SoundInstanceHandle handle = ReadHandle(call->GetArgObject(0));
            const float seconds = call->GetArgFloat(1);
            call->SetReturnByte(soundSystem && std::isfinite(seconds) && soundSystem->IsPlaying(handle) &&
                                soundSystem->Stop(handle, SoundFade{seconds}) == AudioResult::Success);
        }

        void SetVolume(asIScriptGeneric* call)
        {
            ISoundSystem* soundSystem = GetSoundSystem(*call);
            const SoundInstanceHandle handle = ReadHandle(call->GetArgObject(0));
            const float volume = call->GetArgFloat(1);
            call->SetReturnByte(soundSystem && std::isfinite(volume) && soundSystem->IsPlaying(handle) &&
                                soundSystem->SetVolume(handle, volume) == AudioResult::Success);
        }

        void SetPitch(asIScriptGeneric* call)
        {
            ISoundSystem* soundSystem = GetSoundSystem(*call);
            const SoundInstanceHandle handle = ReadHandle(call->GetArgObject(0));
            const float semitones = call->GetArgFloat(1);
            call->SetReturnByte(soundSystem && std::isfinite(semitones) && soundSystem->IsPlaying(handle) &&
                                soundSystem->SetPitch(handle, semitones) == AudioResult::Success);
        }

        void IsPlaying(asIScriptGeneric* call)
        {
            const ISoundSystem* soundSystem = GetSoundSystem(*call);
            call->SetReturnByte(soundSystem && soundSystem->IsPlaying(ReadHandle(call->GetArgObject(0))));
        }
    } // namespace

    void RegisterAudioScriptBindings(Core::IScriptBindingRegistry& registry, AudioScriptBindingState& state)
    {
        if (registry.SetDefaultNamespace("") &&
            registry.RegisterObjectType("SoundHandle", sizeof(ScriptSoundHandle),
                                        asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptSoundHandle>()) &&
            registry.RegisterObjectBehaviour("SoundHandle", asBEHAVE_CONSTRUCT, "void f()",
                                             asFUNCTION(ConstructSoundHandle), asCALL_CDECL_OBJLAST) &&
            registry.RegisterObjectMethod("SoundHandle", "bool IsValid() const",
                                          asFUNCTION(SoundHandleIsValid), asCALL_GENERIC, &state) &&
            registry.SetDefaultNamespace("Audio"))
        {
            registry.RegisterGlobalFunction("SoundHandle Play(const string &in name, float volume = 1.0f)",
                                            asFUNCTION(Play), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("SoundHandle PlayAt(const string &in name, const Vector3 &in position, float volume = 1.0f)",
                                            asFUNCTION(PlayAt), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("bool Stop(SoundHandle handle, float fadeSeconds = -1.0f)",
                                            asFUNCTION(Stop), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("bool SetVolume(SoundHandle handle, float volume)",
                                            asFUNCTION(SetVolume), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("bool SetPitch(SoundHandle handle, float semitones)",
                                            asFUNCTION(SetPitch), asCALL_GENERIC, &state);
            registry.RegisterGlobalFunction("bool IsPlaying(SoundHandle handle)",
                                            asFUNCTION(IsPlaying), asCALL_GENERIC, &state);
        }
        registry.SetDefaultNamespace("");
    }
} // namespace NorvesLib::Modules::Audio::Private
