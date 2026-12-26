// 指定秒の骨の姿勢からルートの移動を取り除き、クリップの重みに従って合成する。
#include "Cinematic/CutscenePoseSampler.h"

#include "Animation/ClipMetadata.h"
#include "Animation/PoseOps.h"
#include "Animation/SkeletalAssetResource.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace NorvesLib::Modules::Cinematic
{
    using namespace Core::Animation;

    namespace
    {
        constexpr double Tau = 6.2831853071795864769;

        // Vector3 は 16 バイト境界にそろう。姿勢をバイト列で比較しても作業領域の以前の値が残らないようにする。
        void ClearVectorPadding(Math::Vector3& value)
        {
            constexpr size_t end = offsetof(Math::Vector3, z) + sizeof(value.z);
            if constexpr (sizeof(value) > end)
            {
                std::memset(reinterpret_cast<unsigned char*>(&value) + end, 0, sizeof(value) - end);
            }
        }

        bool ModelMotion(const Math::Matrix4x4& model, bool yaw, RootMotionDelta& out)
        {
            out = {model.m30, model.m32, 0};
            if (yaw)
            {
                const double x = model.m20, z = model.m22;
                if (x * x + z * z < 1e-16)
                {
                    return false;
                }
                out.Yaw = std::atan2(x, z);
            }
            return out.IsFinite();
        }

        // 姿勢から分離済みとみなせるのは、先頭を原点として全区間を覆う有効な曲線だけ。
        bool IsSeparatedCurve(const Core::Skeletal::SkeletalAnimationClip& clip, size_t jointCount)
        {
            const auto& keys = clip.RootMotion;
            if (clip.RootMotionJoint >= jointCount || keys.size() < 2 || clip.DurationSeconds <= 0 ||
                keys.front().TimeSeconds != 0 || keys.back().TimeSeconds != clip.DurationSeconds ||
                keys.front().TranslationX != 0 || keys.front().TranslationZ != 0 || keys.front().YawRadians != 0)
            {
                return false;
            }
            float previous = -1;
            for (const auto& key : keys)
            {
                if (!std::isfinite(key.TimeSeconds) || key.TimeSeconds <= previous ||
                    key.TimeSeconds > clip.DurationSeconds || !std::isfinite(key.TranslationX) ||
                    !std::isfinite(key.TranslationZ) || !std::isfinite(key.YawRadians))
                {
                    return false;
                }
                previous = key.TimeSeconds;
            }
            return true;
        }
    } // namespace

    bool CutscenePoseSampler::PreparedClip::PrepareRoot(LocalPose& scratch)
    {
        const auto& data = Clip->GetClip();
        const auto& metadata = Clip->GetClipMetadata();
        const auto& settings = metadata.Root;
        ClipMetadataReport report;
        if (!ValidateClipMetadata(metadata, data.DurationSeconds, report))
        {
            return false;
        }

        const auto& parents = Skeleton->GetPoseRuntime().Parents;
        const bool separated = IsSeparatedCurve(data, parents.size());
        uint32_t joint = settings.Joint;
        if (joint == UINT32_MAX && separated)
        {
            joint = data.RootMotionJoint;
        }
        if (joint == UINT32_MAX)
        {
            for (uint32_t i = 0; i < parents.size(); ++i)
            {
                if (parents[i] < 0)
                {
                    joint = i;
                    break;
                }
            }
        }
        if (joint >= parents.size() || parents[joint] >= 0)
        {
            return false;
        }

        RootJoint = UINT32_MAX;
        if (settings.Mode == RootMotionMode::None)
        {
            return true;
        }
        if (!data.RootMotion.empty())
        {
            return separated && joint == data.RootMotionJoint;
        }
        if (!settings.bX && !settings.bZ && !settings.bYaw)
        {
            return true;
        }

        Math::Matrix4x4 model;
        if (!SkeletalPoseBuilder::SampleClipToLocalPose(Context, *Clip, 0.0f, scratch) || joint >= scratch.size() ||
            !SkeletalPoseBuilder::BuildRootModelMatrix(Context, scratch[joint], model) ||
            !ModelMotion(model, settings.bYaw, ReferenceModel))
        {
            return false;
        }
        RootJoint = joint;
        return true;
    }

    bool CutscenePoseSampler::PreparedClip::RemoveRootMotion(LocalPose& pose) const
    {
        if (RootJoint == UINT32_MAX)
        {
            return true;
        }
        const auto& settings = Clip->GetClipMetadata().Root;
        Math::Matrix4x4 model;
        RootMotionDelta current;
        if (RootJoint >= pose.size() || !SkeletalPoseBuilder::BuildRootModelMatrix(Context, pose[RootJoint], model) ||
            !ModelMotion(model, settings.bYaw, current))
        {
            return false;
        }

        // AnimGraphInstance と同じく、基準位置を先に回してから指定軸の変位を求める。
        const double yaw = settings.bYaw ? std::remainder(current.Yaw - ReferenceModel.Yaw, Tau) : 0;
        const auto rotated = ComposeRootMotion({0, 0, yaw}, {ReferenceModel.X, ReferenceModel.Z, 0});
        const RootMotionDelta extracted{settings.bX ? current.X - rotated.X : 0,
                                        settings.bZ ? current.Z - rotated.Z : 0, yaw};
        const auto inverse = InverseRootMotion(extracted);
        JointTransform correction;
        correction.Translation = {float(inverse.X), 0, float(inverse.Z)};
        correction.Rotation = {0, float(std::sin(inverse.Yaw * .5)), 0, float(std::cos(inverse.Yaw * .5))};
        model = model * ToRowMatrix(correction);
        return SkeletalPoseBuilder::RootModelToLocal(Context, model, pose[RootJoint]);
    }

    bool CutscenePoseSampler::Sample(const Core::SkeletalAssetResource& asset, const Math::Matrix4x4& meshTransform,
                                     Container::Span<const EvaluatedAnimationClip> clips, LocalPose& outPose)
    {
        const auto& skeleton = asset.GetSkeleton();
        const auto& mesh = asset.GetMesh();
        if (!skeleton || !mesh)
        {
            return false;
        }

        float total = 0;
        for (const auto& input : clips)
        {
            const float weight = input.Weight;
            if (!std::isfinite(weight) || weight <= 0)
            {
                continue;
            }
            const auto clip = asset.GetClip(Container::StringView(input.Clip));
            if (!clip)
            {
                if (std::find(m_WarnedNames.begin(), m_WarnedNames.end(), input.Clip) == m_WarnedNames.end())
                {
                    m_WarnedNames.push_back(input.Clip);
                    NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ANIMATION stage=clip_missing clip=%s クリップを一意に特定できません。",
                                       input.Clip.c_str());
                }
                continue;
            }

            auto& entry = m_Prepared[clip.get()];
            const bool prepared =
                SkeletalPoseBuilder::IsPreparedFor(entry.Context, *skeleton, *clip, *mesh, meshTransform);
            if (!prepared)
            {
                if (!SkeletalPoseBuilder::Prepare(*skeleton, *clip, *mesh, meshTransform, entry.Context))
                {
                    m_Prepared.erase(clip.get());
                    continue;
                }
                entry.Skeleton = skeleton;
                entry.Mesh = mesh;
                entry.Clip = clip;
            }
            // 姿勢のデータを変えずにルートのメタデータだけが更新されることもある。
            if (!prepared || entry.MetadataRevision != clip->GetMetadataRevision())
            {
                if (!entry.PrepareRoot(m_Sampled))
                {
                    m_Prepared.erase(clip.get());
                    continue;
                }
                entry.MetadataRevision = clip->GetMetadataRevision();
            }

            if (!SkeletalPoseBuilder::SampleClipToLocalPose(entry.Context, *clip, input.ClipTimeSeconds, m_Sampled) ||
                !entry.RemoveRootMotion(m_Sampled))
            {
                continue;
            }
            if (total == 0)
            {
                m_Blended = m_Sampled;
            }
            else if (!PoseOps::BlendInto(m_Blended, m_Sampled, weight / (total + weight)))
            {
                return false;
            }
            total += weight;
        }
        if (total == 0)
        {
            return false;
        }
        for (auto& joint : m_Blended)
        {
            ClearVectorPadding(joint.Translation);
            ClearVectorPadding(joint.Scale);
        }
        outPose.swap(m_Blended);
        return true;
    }

    void CutscenePoseSampler::Reset()
    {
        m_Prepared.clear();
        m_WarnedNames.clear();
        m_Sampled.clear();
        m_Blended.clear();
    }
} // namespace NorvesLib::Modules::Cinematic
