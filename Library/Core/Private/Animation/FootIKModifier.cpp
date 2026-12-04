// 接地設定を検証し、地面に合わせて体と脚の姿勢を補正する。
#include "Animation/FootIKModifier.h"
#include "Animation/Procedural/PoseModifierConfig.h"
#include "Animation/SkeletonResource.h"
#include "Animation/TwoBoneIK.h"
#include "Logging/LogMacros.h"
#include "Math/CriticalDamping.h"
#include "Math/MatrixUtils.h"
#include "Math/QuaternionUtils.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Animation
{
    namespace
    {
        using Error = Procedural::PoseModifierConfigError;
        using Report = Procedural::PoseModifierConfigReport;

        bool IsFinite(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        double Distance(const Math::Vector3& a, const Math::Vector3& b)
        {
            return std::hypot(double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z);
        }

        bool IsFinite(const Math::Matrix4x4& matrix)
        {
            for (float value : matrix.values)
            {
                if (!std::isfinite(value))
                {
                    return false;
                }
            }
            return true;
        }

        bool TryNormalize(Math::Quaternion& rotation)
        {
            const double length = std::sqrt(double(rotation.x) * rotation.x + double(rotation.y) * rotation.y +
                                            double(rotation.z) * rotation.z + double(rotation.w) * rotation.w);
            if (!std::isfinite(length) || length <= Math::Constants::EPSILON)
            {
                return false;
            }
            rotation = {float(rotation.x / length), float(rotation.y / length), float(rotation.z / length),
                        float(rotation.w / length)};
            return true;
        }

        bool TryNormalize(Math::Vector3& direction)
        {
            const double length = std::sqrt(double(direction.x) * direction.x + double(direction.y) * direction.y +
                                            double(direction.z) * direction.z);
            if (!std::isfinite(length) || length <= Math::Constants::EPSILON)
            {
                return false;
            }
            direction = {float(direction.x / length), float(direction.y / length), float(direction.z / length)};
            return true;
        }

        bool TryInverse(const Math::Matrix4x4& matrix, Math::Matrix4x4& inverse)
        {
            const float determinant = Math::MatrixUtils::Determinant(matrix);
            if (!IsFinite(matrix) || !std::isfinite(determinant) ||
                std::abs(determinant) < Math::Constants::EPSILON)
            {
                return false;
            }
            inverse = Math::MatrixUtils::Inverse(matrix);
            return IsFinite(inverse);
        }

        bool TryRotation(const Math::Matrix4x4& matrix, Math::Quaternion& rotation)
        {
            const auto scale = Math::MatrixUtils::ExtractScale(matrix);
            if (!IsFinite(matrix) || !IsFinite(scale) || scale.x <= Math::Constants::EPSILON ||
                scale.y <= Math::Constants::EPSILON || scale.z <= Math::Constants::EPSILON)
            {
                return false;
            }
            const auto pureRotation = Math::MatrixUtils::ExtractRotationRowVector(matrix, scale);
            rotation = FromRowMatrix(pureRotation).Rotation;
            return TryNormalize(rotation);
        }

        bool IsValidTransform(const JointTransform& transform)
        {
            auto rotation = transform.Rotation;
            return IsFinite(transform.Translation) && IsFinite(transform.Scale) && TryNormalize(rotation) &&
                   IsFinite(ToRowMatrix(transform));
        }

        // 根でも同じ式を使い、RootFrame とメッシュノードの逆変換を親の座標系へ含める。
        bool TryParentFrame(const JointTransform& local, const Math::Matrix4x4& model, Math::Matrix4x4& frame)
        {
            Math::Matrix4x4 inverse;
            if (!IsValidTransform(local) || !TryInverse(ToRowMatrix(local), inverse))
            {
                return false;
            }
            frame = inverse * model;
            return IsFinite(frame);
        }

        bool IsJointInRange(int32_t joint, size_t jointCount)
        {
            return joint >= 0 && static_cast<size_t>(joint) < jointCount;
        }

        bool HasValidLegJoints(const FootIKLegSettings& leg, size_t jointCount)
        {
            return leg.JointCount >= 3 && leg.JointCount <= 4 &&
                   std::all_of(leg.Joints, leg.Joints + leg.JointCount,
                               [jointCount](int32_t joint) { return IsJointInRange(joint, jointCount); });
        }

        bool TryLegPole(const FootIKLegSettings& leg, const SkeletonPoseRuntime& skeleton,
                        const Container::VariableArray<Math::Matrix4x4>& models, Math::Vector3& pole)
        {
            pole = leg.Pole;
            if (leg.bAutoPole)
            {
                const int32_t parent = skeleton.Parents[leg.Joints[0]];
                Math::Quaternion parentRotation = Math::Quaternion::Identity;
                if (parent != -1 && (!IsJointInRange(parent, models.size()) ||
                                     !TryRotation(models[parent], parentRotation)))
                {
                    return false;
                }
                pole = parentRotation * leg.PoleInParent;
            }
            return true;
        }

        bool IsValidLegSolve(const TwoBoneIKResult& result, float maxStretch)
        {
            return std::isfinite(result.Stretch) && result.Stretch >= 1.0f && result.Stretch <= maxStretch &&
                   IsFinite(result.PoleUsed);
        }

        struct SolvedAnklePose
        {
            Math::Vector3 Position;
            Math::Quaternion Rotation;
        };

        bool WriteLegPose(LocalPose& pose, const Container::VariableArray<Math::Matrix4x4>& models,
                          const FootIKLegSettings& leg, const TwoBoneIKResult& result,
                          const Math::Quaternion& ankleDelta, SolvedAnklePose* solved)
        {
            // 全関節を一時値で解く。途中の親の更新を反映し、検証後に脚全体を書き込む。
            JointTransform candidates[3];
            Math::Matrix4x4 oldModels[3], inverseModels[3], frames[3];
            Math::Quaternion globals[3];
            for (size_t j = 0; j < 3; ++j)
            {
                const size_t joint = static_cast<size_t>(leg.Joints[j]);
                candidates[j] = pose[joint];
                oldModels[j] = models[joint];
                if (!TryParentFrame(candidates[j], oldModels[j], frames[j]) ||
                    !TryRotation(oldModels[j], globals[j]) || !TryInverse(oldModels[j], inverseModels[j]))
                {
                    return false;
                }
            }
            globals[0] = result.RootDelta * globals[0];
            globals[1] = result.MidDelta * globals[1];
            globals[2] = ankleDelta * globals[2];
            Math::Matrix4x4 updatedModel;
            for (size_t j = 0; j < 3; ++j)
            {
                // 間に省略された骨があっても、旧親から更新済み先祖への相対変換を保存する。
                const auto parentFrame = j == 0 ? frames[j] : frames[j] * inverseModels[j - 1] * updatedModel;
                Math::Quaternion parentRotation;
                if (!TryRotation(parentFrame, parentRotation) || !TryNormalize(globals[j]))
                {
                    return false;
                }
                candidates[j].Rotation = Math::QuaternionUtils::Conjugate(parentRotation) * globals[j];
                if (j > 0 && result.Stretch > 1.0f)
                {
                    candidates[j].Translation *= result.Stretch;
                }
                if (!TryNormalize(candidates[j].Rotation) || !IsValidTransform(candidates[j]))
                {
                    return false;
                }
                updatedModel = ToRowMatrix(candidates[j]) * parentFrame;
                if (!IsFinite(updatedModel))
                {
                    return false;
                }
            }
            for (size_t j = 0; j < 3; ++j)
            {
                pose[leg.Joints[j]] = candidates[j];
            }
            if (solved)
            {
                *solved = {updatedModel.GetTranslationRow(), globals[2]};
            }
            return true;
        }

        class FootIKReapplyModifier final : public IPoseModifier
        {
        public:
            FootIKReapplyModifier(const Container::TSharedPtr<IPoseModifier>& owner, FootIKModifier& footIK)
                : m_Owner(owner), m_FootIK(&footIK)
            {
            }

            int32_t Order() const override
            {
                return Procedural::PoseModifierDefaultOrder::FootIKReapply;
            }

            bool Apply(LocalPose& pose, PoseModifierContext& context) override
            {
                return m_FootIK->Reapply(pose, context);
            }

        private:
            Container::TSharedPtr<IPoseModifier> m_Owner;
            FootIKModifier* m_FootIK;
        };

        Container::String Text(const char* text)
        {
            Container::String result;
            for (const char* p = text; *p; ++p)
            {
                result.push_back(TCHAR(*p));
            }
            return result;
        }

        Identity DefaultFootEvent(Identity name, const char* suffix)
        {
            auto eventName = Text("Foot.");
            eventName += name.ToString();
            eventName += Text(suffix);
            return Identity(eventName);
        }

        Container::String MemberPath(const Container::String& base, const Container::String& member)
        {
            auto path = base;
            if (!member.empty())
            {
                if (!path.empty() && member[0] != TCHAR('['))
                {
                    path.push_back(TCHAR('.'));
                }
                path += member;
            }
            return path;
        }

        Container::String ElementPath(const Container::String& base, size_t index)
        {
            auto path = base;
            path.push_back(TCHAR('['));
            TCHAR digits[3 * sizeof(size_t)];
            size_t count = 0;
            do
            {
                digits[count++] = TCHAR('0' + index % 10);
                index /= 10;
            } while (index);
            while (count)
            {
                path.push_back(digits[--count]);
            }
            path.push_back(TCHAR(']'));
            return path;
        }

        bool Fail(Report& report, Error error, const Container::String& path)
        {
            if (report.Error == Error::None)
            {
                report.Error = error;
                report.Path = path;
            }
            return false;
        }

        bool Keys(JsonValue object, Container::Span<const char* const> allowed,
                  const Container::String& path, Report& report)
        {
            if (!Procedural::CheckPoseModifierKeys(object, allowed, report))
            {
                report.Path = MemberPath(path, report.Path);
                return false;
            }
            return true;
        }

        bool ReadJoint(JsonValue value, const SkeletonResource& skeleton, int32_t& out,
                       const Container::String& path, Report& report)
        {
            if (!value.IsValid())
            {
                return Fail(report, Error::MissingKey, path);
            }
            if (!Procedural::ResolvePoseModifierJoint(value, skeleton, out, report))
            {
                report.Path = MemberPath(path, report.Path);
                return false;
            }
            return true;
        }

        bool ReadNumber(JsonValue object, const char* key, double minimum, double maximum, bool bExclusiveMinimum,
                        float& out, const Container::String& path, Report& report)
        {
            const auto value = object.FindMember(key);
            if (!value.IsValid())
            {
                return true;
            }
            const auto valuePath = MemberPath(path, Text(key));
            if (!value.IsNumber())
            {
                return Fail(report, Error::TypeMismatch, valuePath);
            }
            const double number = value.AsNumber();
            if (!std::isfinite(number) || number < minimum || number > maximum ||
                (bExclusiveMinimum && (number <= minimum || float(number) <= float(minimum))))
            {
                return Fail(report, Error::OutOfRange, valuePath);
            }
            out = float(number);
            return true;
        }

        bool IsDescendant(Container::Span<const int32_t> parents, int32_t joint, int32_t ancestor)
        {
            size_t visited = 0;
            while (joint >= 0 && static_cast<size_t>(joint) < parents.size() && visited++ < parents.size())
            {
                joint = parents[static_cast<size_t>(joint)];
                if (joint == ancestor)
                {
                    return true;
                }
            }
            return false;
        }

        bool ReadPole(JsonValue value, FootIKLegSettings& leg, const Container::String& path, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            if (value.IsString())
            {
                return value.AsString() == Text("auto") || Fail(report, Error::OutOfRange, path);
            }
            if (!value.IsArray())
            {
                return Fail(report, Error::TypeMismatch, path);
            }
            if (value.GetArraySize() != 3)
            {
                return Fail(report, Error::OutOfRange, path);
            }
            double components[3];
            double largest = 0.0;
            for (size_t i = 0; i < 3; ++i)
            {
                const auto component = value.GetArrayElement(i);
                const auto componentPath = ElementPath(path, i);
                if (!component.IsNumber())
                {
                    return Fail(report, Error::TypeMismatch, componentPath);
                }
                components[i] = component.AsNumber();
                if (!std::isfinite(components[i]))
                {
                    return Fail(report, Error::OutOfRange, componentPath);
                }
                largest = std::max(largest, std::abs(components[i]));
            }
            if (largest == 0.0)
            {
                return Fail(report, Error::OutOfRange, path);
            }
            const double x = components[0] / largest;
            const double y = components[1] / largest;
            const double z = components[2] / largest;
            const double scaledLength = std::sqrt(x * x + y * y + z * z);
            if (largest < 1e-6 && largest * scaledLength < 1e-6)
            {
                return Fail(report, Error::OutOfRange, path);
            }
            leg.bAutoPole = false;
            leg.Pole = {float(x / scaledLength), float(y / scaledLength), float(z / scaledLength)};
            return true;
        }

        // 行列は位置とスケール、四元数は純粋な回転の合成に使う。
        bool RestGlobal(const SkeletonResource& skeleton, int32_t joint, Math::Vector3& position,
                        Math::Quaternion& rotation)
        {
            const auto& runtime = skeleton.GetPoseRuntime();
            const auto& parents = runtime.Parents;
            const auto& rest = skeleton.GetAuthorRestPose();
            const bool bHasJoint = joint != -1;
            if (rest.size() != parents.size())
            {
                return false;
            }
            Math::Matrix4x4 matrix = Math::Matrix4x4::Identity;
            rotation = Math::Quaternion::Identity;
            size_t visited = 0;
            while (joint != -1)
            {
                if (joint < 0 || static_cast<size_t>(joint) >= parents.size() || visited++ >= parents.size())
                {
                    return false;
                }
                const size_t index = static_cast<size_t>(joint);
                const auto& source = rest[index];
                if (!Skeletal::IsValidSkeletalRestTransform(source))
                {
                    return false;
                }
                const auto& q = source.Rotation;
                const double length = std::sqrt(double(q.X) * q.X + double(q.Y) * q.Y +
                                                double(q.Z) * q.Z + double(q.W) * q.W);
                JointTransform local;
                local.Translation = {source.Translation.X, source.Translation.Y, source.Translation.Z};
                local.Rotation = {float(q.X / length), float(q.Y / length), float(q.Z / length), float(q.W / length)};
                local.Scale = {source.Scale.X, source.Scale.Y, source.Scale.Z};
                matrix = matrix * ToRowMatrix(local);
                rotation = local.Rotation * rotation;
                joint = parents[index];
            }
            // split 骨格の静的親を合成する。メッシュ変換は設定読み込み時には取得できない。
            if (bHasJoint && runtime.bSplit)
            {
                matrix = matrix * runtime.RootFrame;
                rotation = FromRowMatrix(runtime.RootFrame).Rotation * rotation;
            }
            for (float value : matrix.values)
            {
                if (!std::isfinite(value))
                {
                    return false;
                }
            }
            const double length = std::sqrt(double(rotation.x) * rotation.x + double(rotation.y) * rotation.y +
                                            double(rotation.z) * rotation.z + double(rotation.w) * rotation.w);
            if (!std::isfinite(length) || length == 0.0)
            {
                return false;
            }
            rotation = {float(rotation.x / length), float(rotation.y / length), float(rotation.z / length),
                        float(rotation.w / length)};
            position = matrix.GetTranslationRow();
            return true;
        }

        bool AutoPole(const SkeletonResource& skeleton, FootIKLegSettings& leg)
        {
            Math::Vector3 root, mid, ankle, parentPosition;
            Math::Quaternion unused, parentRotation;
            const auto& parents = skeleton.GetPoseRuntime().Parents;
            const int32_t parent = parents[static_cast<size_t>(leg.Joints[0])];
            if (!RestGlobal(skeleton, leg.Joints[0], root, unused) ||
                !RestGlobal(skeleton, leg.Joints[1], mid, unused) ||
                !RestGlobal(skeleton, leg.Joints[2], ankle, unused) ||
                !RestGlobal(skeleton, parent, parentPosition, parentRotation))
            {
                return false;
            }
            const double axis[3] = {double(ankle.x) - root.x, double(ankle.y) - root.y, double(ankle.z) - root.z};
            const double offset[3] = {double(mid.x) - root.x, double(mid.y) - root.y, double(mid.z) - root.z};
            const double axisSquared = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
            if (!(axisSquared > 0.0) || !std::isfinite(axisSquared))
            {
                return false;
            }
            const double projection = (offset[0] * axis[0] + offset[1] * axis[1] + offset[2] * axis[2]) / axisSquared;
            const double x = offset[0] - axis[0] * projection;
            const double y = offset[1] - axis[1] * projection;
            const double z = offset[2] - axis[2] * projection;
            const double length = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(length) || length < 1e-5)
            {
                return false;
            }
            const Math::Vector3 direction(float(x / length), float(y / length), float(z / length));
            const Math::Quaternion inverse(-parentRotation.x, -parentRotation.y, -parentRotation.z, parentRotation.w);
            leg.PoleInParent = (inverse * direction).Normalized();
            return true;
        }

        bool ReadLegPlant(JsonValue value, FootIKLegSettings& leg, const Container::String& path, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const auto plantPath = MemberPath(path, Text("plant"));
            const char* const keys[] = {"downEvent", "upEvent"};
            if (!Keys(value, keys, plantPath, report))
            {
                return false;
            }
            for (size_t i = 0; i < 2; ++i)
            {
                const auto event = value.FindMember(keys[i]);
                if (!event.IsValid())
                {
                    continue;
                }
                const auto eventPath = MemberPath(plantPath, Text(keys[i]));
                if (!event.IsString())
                {
                    return Fail(report, Error::TypeMismatch, eventPath);
                }
                if (event.AsString().empty())
                {
                    return Fail(report, Error::OutOfRange, eventPath);
                }
                (i == 0 ? leg.DownEvent : leg.UpEvent) = Identity(event.AsString());
            }
            return true;
        }

        bool ReadLeg(JsonValue value, const SkeletonResource& skeleton, FootIKSettings& settings,
                     const Container::String& path, Report& report)
        {
            const char* const keys[] = {"name", "chain", "pole", "sole", "maxStretch", "plant"};
            if (!Keys(value, keys, path, report))
            {
                return false;
            }
            const auto name = value.FindMember("name");
            const auto namePath = MemberPath(path, Text("name"));
            if (!name.IsValid())
            {
                return Fail(report, Error::MissingKey, namePath);
            }
            if (!name.IsString())
            {
                return Fail(report, Error::TypeMismatch, namePath);
            }
            FootIKLegSettings leg;
            leg.Name = Identity(name.AsString());
            leg.DownEvent = DefaultFootEvent(leg.Name, ".Down");
            leg.UpEvent = DefaultFootEvent(leg.Name, ".Up");
            for (const auto& previous : settings.Legs)
            {
                if (previous.Name == leg.Name)
                {
                    return Fail(report, Error::DuplicateKey, namePath);
                }
            }
            const auto chain = value.FindMember("chain");
            const auto chainPath = MemberPath(path, Text("chain"));
            if (!chain.IsValid())
            {
                return Fail(report, Error::MissingKey, chainPath);
            }
            if (!chain.IsArray())
            {
                return Fail(report, Error::TypeMismatch, chainPath);
            }
            if (chain.GetArraySize() < 3 || chain.GetArraySize() > 4)
            {
                return Fail(report, Error::OutOfRange, chainPath);
            }
            const auto& parents = skeleton.GetPoseRuntime().Parents;
            leg.JointCount = static_cast<uint32_t>(chain.GetArraySize());
            for (uint32_t i = 0; i < leg.JointCount; ++i)
            {
                const auto jointPath = ElementPath(chainPath, i);
                if (!ReadJoint(chain.GetArrayElement(i), skeleton, leg.Joints[i], jointPath, report))
                {
                    return false;
                }
                if (leg.Joints[i] < 0 || static_cast<size_t>(leg.Joints[i]) >= parents.size())
                {
                    return Fail(report, Error::OutOfRange, jointPath);
                }
                for (uint32_t j = 0; j < i; ++j)
                {
                    if (leg.Joints[j] == leg.Joints[i])
                    {
                        return Fail(report, Error::OutOfRange, jointPath);
                    }
                }
                if (i > 0 && !IsDescendant(parents, leg.Joints[i], leg.Joints[i - 1]))
                {
                    return Fail(report, Error::OutOfRange, jointPath);
                }
            }
            const auto polePath = MemberPath(path, Text("pole"));
            if (!ReadPole(value.FindMember("pole"), leg, polePath, report) ||
                !ReadLegPlant(value.FindMember("plant"), leg, path, report) ||
                !ReadNumber(value, "sole", 0, 0.5, false, leg.Sole, path, report) ||
                !ReadNumber(value, "maxStretch", 1, 1.5, false, leg.MaxStretch, path, report))
            {
                return false;
            }
            if (leg.bAutoPole && !AutoPole(skeleton, leg))
            {
                return Fail(report, Error::OutOfRange, polePath);
            }
            settings.Legs.push_back(leg);
            return true;
        }

        bool ReadBody(JsonValue value, const SkeletonResource& skeleton, FootIKBodySettings& body, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const auto path = Text("body");
            const char* const keys[] = {"pelvis", "chest", "maxDrop", "maxRaise", "smoothTime"};
            if (!Keys(value, keys, path, report) ||
                !ReadJoint(value.FindMember("pelvis"), skeleton, body.Pelvis, MemberPath(path, Text("pelvis")), report) ||
                !ReadJoint(value.FindMember("chest"), skeleton, body.Chest, MemberPath(path, Text("chest")), report))
            {
                return false;
            }
            const auto& parents = skeleton.GetPoseRuntime().Parents;
            if (body.Pelvis < 0 || body.Chest < 0 || static_cast<size_t>(body.Pelvis) >= parents.size() ||
                static_cast<size_t>(body.Chest) >= parents.size() ||
                (body.Chest != body.Pelvis && !IsDescendant(parents, body.Chest, body.Pelvis)))
            {
                return Fail(report, Error::OutOfRange, MemberPath(path, Text("chest")));
            }
            if (!ReadNumber(value, "maxDrop", 0, 2, false, body.Balance.MaxDrop, path, report) ||
                !ReadNumber(value, "maxRaise", 0, 2, false, body.Balance.MaxRaise, path, report) ||
                !ReadNumber(value, "smoothTime", 0, 5, false, body.Balance.SmoothTime, path, report))
            {
                return false;
            }
            body.bEnabled = true;
            return true;
        }

        bool ReadGround(JsonValue value, FootIKGroundSettings& ground, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const auto path = Text("ground");
            const char* const keys[] = {"rayUp", "rayDown", "maxSlopeDeg", "layerMask"};
            if (!Keys(value, keys, path, report) ||
                !ReadNumber(value, "rayUp", 0, 10, false, ground.RayUp, path, report) ||
                !ReadNumber(value, "rayDown", 0, 20, true, ground.RayDown, path, report) ||
                !ReadNumber(value, "maxSlopeDeg", 0, 89, false, ground.MaxSlopeDeg, path, report))
            {
                return false;
            }
            const auto mask = value.FindMember("layerMask");
            if (mask.IsValid())
            {
                const auto maskPath = MemberPath(path, Text("layerMask"));
                if (!mask.IsIntegerLiteral())
                {
                    return Fail(report, Error::TypeMismatch, maskPath);
                }
                const double number = mask.AsNumber();
                if (!std::isfinite(number) || number < 0 || number > double(UINT32_MAX))
                {
                    return Fail(report, Error::OutOfRange, maskPath);
                }
                ground.LayerMask = mask.AsUInt32();
            }
            return true;
        }

        bool ReadPlant(JsonValue value, FootIKSettings& settings, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const auto path = Text("plant");
            const char* const keys[] = {"enabled", "heightThreshold", "speedThreshold", "liftHeight",
                                        "releaseBlendSeconds"};
            if (!Keys(value, keys, path, report))
            {
                return false;
            }
            settings.bPlantEnabled = true;
            const auto enabled = value.FindMember("enabled");
            if (enabled.IsValid())
            {
                if (!enabled.IsBoolean())
                {
                    return Fail(report, Error::TypeMismatch, MemberPath(path, Text("enabled")));
                }
                settings.bPlantEnabled = enabled.AsBool();
            }
            return ReadNumber(value, "heightThreshold", -0.5, 0.5, false, settings.Plant.HeightThreshold, path, report) &&
                   ReadNumber(value, "speedThreshold", 0, 10, false, settings.Plant.SpeedThreshold, path, report) &&
                   ReadNumber(value, "liftHeight", 0, 2, true, settings.Plant.LiftHeight, path, report) &&
                   ReadNumber(value, "releaseBlendSeconds", 0, 2, false, settings.Plant.ReleaseBlendSeconds, path, report);
        }

        bool ReadLand(JsonValue value, FootLandSettings& land, Report& report)
        {
            if (!value.IsValid())
            {
                return true;
            }
            const auto path = Text("land");
            const char* const keys[] = {"blendSeconds", "snapDistance", "teleportDistance"};
            return Keys(value, keys, path, report) &&
                   ReadNumber(value, "blendSeconds", 0, 5, false, land.BlendSeconds, path, report) &&
                   ReadNumber(value, "snapDistance", 0, 2, false, land.SnapDistance, path, report) &&
                   ReadNumber(value, "teleportDistance", 0, 100, true, land.TeleportDistance, path, report);
        }
    } // namespace

    FootIKModifier::FootIKModifier(FootIKSettings settings) : m_Settings(std::move(settings))
    {
        for (auto& leg : m_Settings.Legs)
        {
            if (!leg.DownEvent.IsValid())
            {
                leg.DownEvent = DefaultFootEvent(leg.Name, ".Down");
            }
            if (!leg.UpEvent.IsValid())
            {
                leg.UpEvent = DefaultFootEvent(leg.Name, ".Up");
            }
        }
        m_LegStates.resize(m_Settings.Legs.size());
        m_Probes.resize(m_Settings.Legs.size());
        m_BodySamples.resize(m_Settings.Legs.size());
    }

    int32_t FootIKModifier::Order() const
    {
        return Procedural::PoseModifierDefaultOrder::FootIK;
    }

    FootIKModifier* FootIKModifier::AsFootIKModifier()
    {
        return this;
    }

    bool FootIKModifier::Apply(LocalPose& pose, PoseModifierContext& context)
    {
        ClearSolvedLegs();
        const float w = context.Weight;
        const float dt = context.DeltaSeconds;
        const auto& ground = m_Settings.Ground;
        const auto& body = m_Settings.Body;
        const auto& plant = m_Settings.Plant;
        const auto& land = m_Settings.Land;
        if (!std::isfinite(w) || w < 0.0f || w > 1.0f || !std::isfinite(dt) || dt < 0.0f ||
            !std::isfinite(body.Balance.SmoothTime) || body.Balance.SmoothTime < 0.0f ||
            !std::isfinite(ground.RayUp) || ground.RayUp < 0.0f || !std::isfinite(ground.RayDown) ||
            ground.RayDown <= 0.0f || !std::isfinite(ground.RayUp + ground.RayDown) ||
            !std::isfinite(ground.MaxSlopeDeg) || ground.MaxSlopeDeg < 0.0f || ground.MaxSlopeDeg >= 90.0f ||
            !std::isfinite(plant.HeightThreshold) || !std::isfinite(plant.SpeedThreshold) ||
            plant.SpeedThreshold < 0.0f || !std::isfinite(plant.LiftHeight) || plant.LiftHeight <= 0.0f ||
            !std::isfinite(plant.ReleaseBlendSeconds) || plant.ReleaseBlendSeconds < 0.0f ||
            !std::isfinite(land.BlendSeconds) || land.BlendSeconds < 0.0f ||
            !std::isfinite(land.SnapDistance) || land.SnapDistance < 0.0f ||
            !std::isfinite(land.TeleportDistance) || land.TeleportDistance <= 0.0f ||
            pose.size() != context.Skeleton.Parents.size())
        {
            return false;
        }
        for (const auto& leg : m_Settings.Legs)
        {
            if (!HasValidLegJoints(leg, pose.size()) || !std::isfinite(leg.Sole) || leg.Sole < 0.0f ||
                !std::isfinite(leg.MaxStretch) || leg.MaxStretch < 1.0f)
            {
                return false;
            }
        }
        if (body.bEnabled && (!IsJointInRange(body.Pelvis, pose.size()) ||
                              !IsJointInRange(body.Chest, pose.size())))
        {
            return false;
        }
        const auto* models = context.GetJointModelMatrices();
        Math::Matrix4x4 worldToMesh;
        if (!models || models->size() != pose.size() || !TryInverse(context.MeshToWorld, worldToMesh))
        {
            return false;
        }
        auto up = Math::MatrixUtils::TransformVectorRowVector(worldToMesh, Math::Vector3::UnitY);
        const auto ownerPosition = context.MeshToWorld.GetTranslationRow();
        const float originY = ownerPosition.y;
        if (!TryNormalize(up) || !IsFinite(ownerPosition))
        {
            return false;
        }
        if (m_bTeleportRequested ||
            (m_bHasOwnerPosition && Distance(ownerPosition, m_PreviousOwnerPosition) > m_Settings.Land.TeleportDistance))
        {
            for (auto& state : m_LegStates)
            {
                state.Plant.Reset();
            }
        }
        m_PreviousOwnerPosition = ownerPosition;
        m_bHasOwnerPosition = true;
        m_bTeleportRequested = false;
        const bool bGrounded = context.HasDriveSignals() ? context.GetDriveSignals().bGrounded : true;

        // 全脚の問い合わせを一度に行う。配列は構築時に確保して使い回す。
        for (size_t i = 0; i < m_Settings.Legs.size(); ++i)
        {
            const auto& leg = m_Settings.Legs[i];
            auto& state = m_LegStates[i];
            state.bUsable = true;
            for (uint32_t j = 0; j < leg.JointCount; ++j)
            {
                const auto scale = Math::MatrixUtils::ExtractScale((*models)[leg.Joints[j]]);
                const float minimum = std::min({scale.x, scale.y, scale.z});
                const float maximum = std::max({scale.x, scale.y, scale.z});
                if (!IsFinite(scale) || minimum <= Math::Constants::EPSILON)
                {
                    state.bUsable = false;
                }
                else if (maximum / minimum - 1.0f > 1e-3f)
                {
                    state.bUsable = false;
                    if (!state.bWarnedScale)
                    {
                        NORVES_LOG_WARNING("Animation", "脚 %zu は非一様スケールのため接地 IK を省略します。", i);
                        state.bWarnedScale = true;
                    }
                }
            }
            state.FootWorld = Math::MatrixUtils::TransformPointRowVector(
                context.MeshToWorld, (*models)[leg.Joints[leg.JointCount - 1]].GetTranslationRow());
            auto& probe = m_Probes[i];
            probe.OriginAbove = state.FootWorld + Math::Vector3(0.0f, ground.RayUp, 0.0f);
            probe.MaxDown = ground.RayUp + ground.RayDown;
            probe.Result = {};
            probe.Result.Status = EGroundQueryStatus::NotReady;
        }
        if (m_GroundQuery)
        {
            m_GroundQuery->QueryBatch(m_Probes);
        }
        const double minimumNormalY = std::cos(double(ground.MaxSlopeDeg) * double(Math::Constants::PI) / 180.0);
        for (size_t i = 0; i < m_Settings.Legs.size(); ++i)
        {
            const auto& leg = m_Settings.Legs[i];
            auto& state = m_LegStates[i];
            auto hit = m_Probes[i].Result;
            const bool bFiniteFoot = IsFinite(state.FootWorld) && IsFinite(m_Probes[i].OriginAbove);
            if (!bFiniteFoot)
            {
                state.bUsable = false;
                hit.Status = EGroundQueryStatus::Unavailable;
            }
            if (hit.Status == EGroundQueryStatus::Hit)
            {
                if (!IsFinite(hit.Point) || !TryNormalize(hit.Normal))
                {
                    hit.Status = EGroundQueryStatus::Unavailable;
                }
                else if (double(hit.Normal.y) < minimumNormalY)
                {
                    hit.Status = EGroundQueryStatus::TooSteep;
                }
            }
            state.Status = hit.Status;
            bool bSuccess = state.bUsable && hit.Status == EGroundQueryStatus::Hit;
            if (bSuccess)
            {
                state.LastHit = hit;
                state.bHasHit = true;
            }
            state.ToeTargetWorld = state.FootWorld;
            if (bFiniteFoot)
            {
                state.PlantInput = {};
                state.PlantInput.AnimToeWorld = state.FootWorld;
                state.PlantInput.OriginY = originY;
                state.PlantInput.Sole = leg.Sole;
                state.PlantInput.bHasGround = state.bHasHit;
                state.PlantInput.GroundPoint = state.bHasHit ? state.LastHit.Point : state.FootWorld;
                state.PlantInput.bGrounded = bGrounded;
                state.PlantInput.DeltaSeconds = dt;
                if (m_Settings.bPlantEnabled)
                {
                    // 脚に関係する最後の一件だけを採り、連続する窓の境界でも固定位置を保つ。
                    const AnimEventInfo* latestEvent = nullptr;
                    bool bLatestDown = false;
                    for (const auto& event : context.PendingEvents)
                    {
                        const bool bStart = event.Kind == AnimEventKind::Point || event.Kind == AnimEventKind::Begin;
                        const bool bDown = event.Name == leg.DownEvent && bStart;
                        const bool bUp = (event.Name == leg.UpEvent && bStart) ||
                                        (event.Name == leg.DownEvent && event.Kind == AnimEventKind::End);
                        if (!bDown && !bUp)
                        {
                            continue;
                        }
                        if (!latestEvent || event.Batch > latestEvent->Batch ||
                            (event.Batch == latestEvent->Batch &&
                             (event.OffsetSeconds > latestEvent->OffsetSeconds ||
                              (event.OffsetSeconds == latestEvent->OffsetSeconds &&
                               event.Sequence > latestEvent->Sequence))))
                        {
                            latestEvent = &event;
                            bLatestDown = bDown;
                        }
                    }
                    if (latestEvent)
                    {
                        state.PlantInput.bDownEvent = bLatestDown;
                        state.PlantInput.bUpEvent = !bLatestDown;
                    }
                }
                FootPlantOutput plantOutput;
                if (state.Plant.Update(state.PlantInput, plant, land, plantOutput))
                {
                    state.LandWeight = plantOutput.LandWeight;
                    if (m_Settings.bPlantEnabled && plantOutput.bHasTarget)
                    {
                        state.ToeTargetWorld = plantOutput.ToeTargetWorld;
                    }
                    else if (state.bHasHit)
                    {
                        const float animLift = state.FootWorld.y - originY;
                        state.ToeTargetWorld.y = state.LastHit.Point.y + std::max(animLift, leg.Sole);
                    }
                }
                else
                {
                    // 有限な入力でも目標位置が表現範囲を超えた脚は、その履歴を保って飛ばす。
                    state.Status = EGroundQueryStatus::Unavailable;
                    state.bUsable = false;
                    bSuccess = false;
                }
            }
            if (!IsFinite(state.ToeTargetWorld) ||
                !std::isfinite(state.ToeTargetWorld.y - state.FootWorld.y))
            {
                state.Status = EGroundQueryStatus::Unavailable;
                state.bUsable = false;
                bSuccess = false;
            }
            const float targetWeight = bSuccess ? 1.0f : 0.0f;
            if (body.Balance.SmoothTime == 0.0f)
            {
                state.Weight = targetWeight;
                state.Velocity = 0.0f;
            }
            else if (!Math::TryCriticalDamp(state.Weight, state.Velocity, targetWeight, body.Balance.SmoothTime, dt))
            {
                return false;
            }
            state.Weight = std::clamp(state.Weight, 0.0f, 1.0f);
            const bool bBodySuccess = bSuccess && state.LandWeight > 0.0f;
            float bodyDelta = bBodySuccess ? state.ToeTargetWorld.y - state.FootWorld.y : 0.0f;
            if (bBodySuccess && state.LandWeight != 1.0f)
            {
                bodyDelta *= state.LandWeight;
            }
            m_BodySamples[i] = {bodyDelta, leg.bFront, bBodySuccess};
        }

        // 体を先に動かす。足先の目標は補正前のワールド位置を基準に固定する。
        if (body.bEnabled)
        {
            const auto bodyDirection = (*models)[body.Chest].GetTranslationRow() -
                                       (*models)[body.Pelvis].GetTranslationRow();
            const auto horizontal = bodyDirection - up * Math::Vector3::Dot(bodyDirection, up);
            const float horizontalDistance = horizontal.Length();
            BodyBalanceOutput output;
            if (!m_BodyBalance.Update(m_BodySamples, body.Balance, horizontalDistance, dt, output))
            {
                return false;
            }
            if (w > 0.0f)
            {
                auto pelvis = pose[body.Pelvis];
                Math::Matrix4x4 frame, inverseFrame;
                if (!TryParentFrame(pelvis, (*models)[body.Pelvis], frame) || !TryInverse(frame, inverseFrame))
                {
                    return false;
                }
                pelvis.Translation += Math::MatrixUtils::TransformVectorRowVector(
                    inverseFrame, up * (output.PelvisOffset * w));
                if (!IsValidTransform(pelvis))
                {
                    return false;
                }
                const auto originalPelvis = pose[body.Pelvis];
                auto pitch = Math::Quaternion::Identity;
                if (!m_PitchJoints.empty() && horizontalDistance >= 1e-4f)
                {
                    Math::Quaternion meshRotation;
                    if (!TryRotation(context.MeshNodeTransform, meshRotation))
                    {
                        return false;
                    }
                    const auto axis = Math::Vector3::Cross(horizontal / horizontalDistance, up);
                    const auto modelPitch = Math::QuaternionUtils::FromAxisAngle(axis, output.PitchRadians * w);
                    pitch = meshRotation * modelPitch * Math::QuaternionUtils::Conjugate(meshRotation);
                    if (!TryNormalize(pitch))
                    {
                        return false;
                    }
                }
                m_PitchShares.resize(m_PitchJoints.size());
                for (size_t i = 0; i < m_PitchJoints.size(); ++i)
                {
                    m_PitchShares[i] = {m_PitchJoints[i], 1.0f / float(m_PitchJoints.size())};
                }
                pose[body.Pelvis] = pelvis;
                if (!m_PitchShares.empty() &&
                    !Procedural::TryDistributeModelRotation(pose, context.Skeleton, m_PitchShares, pitch))
                {
                    pose[body.Pelvis] = originalPelvis;
                    return false;
                }
                context.Invalidate();
                models = context.GetJointModelMatrices();
                if (!models)
                {
                    return false;
                }
            }
        }

        for (size_t i = 0; i < m_Settings.Legs.size(); ++i)
        {
            const auto& leg = m_Settings.Legs[i];
            auto& state = m_LegStates[i];
            // 着地重みが 1 なら従来と同じ演算順にする。
            const float lw = state.LandWeight == 1.0f ? state.Weight * w : state.Weight * state.LandWeight * w;
            if (!state.bUsable || !state.bHasHit || lw <= 0.0f)
            {
                continue;
            }
            models = context.GetJointModelMatrices();
            if (!models)
            {
                return false;
            }
            const auto root = (*models)[leg.Joints[0]].GetTranslationRow();
            const auto mid = (*models)[leg.Joints[1]].GetTranslationRow();
            const auto ankle = (*models)[leg.Joints[2]].GetTranslationRow();
            const auto toe = (*models)[leg.Joints[leg.JointCount - 1]].GetTranslationRow();
            auto toeTarget = Math::MatrixUtils::TransformPointRowVector(worldToMesh, state.ToeTargetWorld);
            auto normal = Math::MatrixUtils::TransformVectorRowVector(worldToMesh, state.LastHit.Normal);
            if (!IsFinite(toeTarget) || !TryNormalize(normal))
            {
                continue;
            }
            auto align = Math::QuaternionUtils::Slerp(Math::Quaternion::Identity,
                Math::QuaternionUtils::FromToRotation(up, normal), lw);
            if (!TryNormalize(align))
            {
                continue;
            }
            auto ankleTarget = leg.JointCount == 4 ? toeTarget - align * (toe - ankle) : toeTarget;
            if (m_Settings.bPlantEnabled && state.Plant.GetPhase() == EFootPlantPhase::Planted)
            {
                if (!IsFinite(root) || !IsFinite(mid) || !IsFinite(ankle) || !IsFinite(ankleTarget))
                {
                    continue;
                }
                const double maximumDistance = (Distance(mid, root) + Distance(ankle, mid)) * leg.MaxStretch;
                if (Distance(ankleTarget, root) > maximumDistance)
                {
                    FootPlantOutput released;
                    if (!state.Plant.Release(state.PlantInput, plant, land, released))
                    {
                        continue;
                    }
                    state.ToeTargetWorld = released.ToeTargetWorld;
                    toeTarget = Math::MatrixUtils::TransformPointRowVector(worldToMesh, state.ToeTargetWorld);
                    ankleTarget = leg.JointCount == 4 ? toeTarget - align * (toe - ankle) : toeTarget;
                    if (!IsFinite(toeTarget) || !IsFinite(ankleTarget))
                    {
                        continue;
                    }
                }
            }
            TwoBoneIKInput input;
            input.Root = root;
            input.Mid = mid;
            input.End = ankle;
            input.Target = ankle + (ankleTarget - ankle) * lw;
            if (!TryLegPole(leg, context.Skeleton, *models, input.Pole))
            {
                continue;
            }
            input.FallbackPole = state.bHasPole ? state.PoleUsed : input.Pole;
            input.MaxStretch = leg.MaxStretch;
            input.SoftLimitWidth = 0.0f;
            if (!IsFinite(input.Target) || !IsFinite(input.Pole) || !IsFinite(input.FallbackPole))
            {
                continue;
            }
            const auto result = SolveTwoBoneIK(input);
            if (!IsValidLegSolve(result, leg.MaxStretch))
            {
                continue;
            }

            SolvedAnklePose solved;
            if (!WriteLegPose(pose, *models, leg, result, align, &solved))
            {
                continue;
            }
            state.AimedAnkle = input.Target;
            state.SolvedAnkle = solved.Position;
            state.SolvedAnkleRotation = solved.Rotation;
            state.SolvedWeight = lw;
            state.SolvedStretch = result.Stretch;
            state.bHasSolved = true;
            state.PoleUsed = result.PoleUsed;
            state.bHasPole = true;
            context.Invalidate();
        }
        return true;
    }

    void FootIKModifier::ClearSolvedLegs()
    {
        for (auto& state : m_LegStates)
        {
            state.bHasSolved = false;
        }
    }

    bool FootIKModifier::Reapply(LocalPose& pose, PoseModifierContext& context)
    {
        if (std::none_of(m_LegStates.begin(), m_LegStates.end(),
                         [](const LegState& state) { return state.bHasSolved; }))
        {
            return true;
        }
        if (pose.size() != context.Skeleton.Parents.size() ||
            !std::all_of(m_Settings.Legs.begin(), m_Settings.Legs.end(),
                         [&](const FootIKLegSettings& leg) { return HasValidLegJoints(leg, pose.size()); }))
        {
            ClearSolvedLegs();
            return false;
        }

        for (size_t i = 0; i < m_Settings.Legs.size(); ++i)
        {
            const auto& leg = m_Settings.Legs[i];
            auto& state = m_LegStates[i];
            if (!std::exchange(state.bHasSolved, false) || !(state.SolvedWeight > 0.0f))
            {
                continue;
            }
            const auto* models = context.GetJointModelMatrices();
            if (!models || models->size() != pose.size())
            {
                ClearSolvedLegs();
                return false;
            }

            const auto root = (*models)[leg.Joints[0]].GetTranslationRow();
            const auto mid = (*models)[leg.Joints[1]].GetTranslationRow();
            const auto& ankleModel = (*models)[leg.Joints[2]];
            const auto ankle = ankleModel.GetTranslationRow();
            Math::Quaternion ankleRotation;
            if (!IsFinite(root) || !IsFinite(mid) || !TryRotation(ankleModel, ankleRotation))
            {
                continue;
            }
            if (Distance(ankle, state.SolvedAnkle) <= 1e-6 &&
                std::abs(Math::QuaternionUtils::Dot(ankleRotation, state.SolvedAnkleRotation)) >= 1.0f - 1e-7f)
            {
                // 後段で足首が動いていなければ、丸め誤差による姿勢の変化も避ける。
                continue;
            }

            auto targetRotation = Math::QuaternionUtils::Slerp(
                ankleRotation, state.SolvedAnkleRotation, state.SolvedWeight);
            if (!TryNormalize(targetRotation))
            {
                continue;
            }
            TwoBoneIKInput input;
            input.Root = root;
            input.Mid = mid;
            input.End = ankle;
            // 後段で足首が d = 今の足首 − 解いた足首 だけ動いたとき、FootIK を後で掛けた目標は
            // 狙った目標 + (1 − 重み) × d になる。重み 1 なら狙った目標そのものを使う。
            // 狙った目標に届いていたなら、今の足首から解いた足首へ重みの割合だけ戻す式と同じになる。
            input.Target = state.AimedAnkle + (ankle - state.SolvedAnkle) * (1.0f - state.SolvedWeight);
            if (!TryLegPole(leg, context.Skeleton, *models, input.Pole))
            {
                continue;
            }
            input.FallbackPole = state.bHasPole ? state.PoleUsed : input.Pole;
            // 現在の区間長は Apply で伸びているため、残りの倍率だけ使う。
            input.MaxStretch = std::max(1.0f, leg.MaxStretch / state.SolvedStretch);
            input.SoftLimitWidth = 0.0f;
            if (!IsFinite(input.Target) || !IsFinite(input.Pole) || !IsFinite(input.FallbackPole))
            {
                continue;
            }
            const auto result = SolveTwoBoneIK(input);
            if (!IsValidLegSolve(result, input.MaxStretch))
            {
                continue;
            }

            const auto ankleDelta = targetRotation * Math::QuaternionUtils::Conjugate(ankleRotation);
            if (WriteLegPose(pose, *models, leg, result, ankleDelta, nullptr))
            {
                context.Invalidate();
            }
        }
        return true;
    }

    Container::TSharedPtr<IPoseModifier> MakeFootIKReapplyModifier(const Container::TSharedPtr<IPoseModifier>& footIK)
    {
        auto* modifier = FindFootIKModifier(footIK.get());
        if (!modifier)
        {
            return {};
        }
        return Container::MakeShared<FootIKReapplyModifier>(footIK, *modifier);
    }

    void FootIKModifier::SetGroundQuery(const IGroundQuery* query)
    {
        m_GroundQuery = query;
    }

    const IGroundQuery* FootIKModifier::GetGroundQuery() const
    {
        return m_GroundQuery;
    }

    const FootIKSettings& FootIKModifier::GetSettings() const
    {
        return m_Settings;
    }

    void FootIKModifier::Reset()
    {
        for (auto& state : m_LegStates)
        {
            state = {};
        }
        for (auto& probe : m_Probes)
        {
            probe = {};
        }
        for (auto& sample : m_BodySamples)
        {
            sample = {};
        }
        m_BodyBalance.Reset();
        m_PreviousOwnerPosition = Math::Vector3();
        m_bHasOwnerPosition = false;
        m_bTeleportRequested = false;
    }

    EFootPlantPhase FootIKModifier::GetLegPlantPhase(size_t leg) const
    {
        return m_Settings.bPlantEnabled && leg < m_LegStates.size()
                   ? m_LegStates[leg].Plant.GetPhase() : EFootPlantPhase::Swing;
    }

    float FootIKModifier::GetLegLandWeight(size_t leg) const
    {
        return leg < m_LegStates.size() ? m_LegStates[leg].LandWeight : 0.0f;
    }

    Math::Vector3 FootIKModifier::GetLegToeTargetWorld(size_t leg) const
    {
        return leg < m_LegStates.size() ? m_LegStates[leg].ToeTargetWorld : Math::Vector3();
    }

    void FootIKModifier::NotifyTeleport()
    {
        m_bTeleportRequested = true;
    }

    float FootIKModifier::GetLegWeight(size_t leg) const
    {
        return leg < m_LegStates.size() ? m_LegStates[leg].Weight : 0.0f;
    }

    EGroundQueryStatus FootIKModifier::GetLegStatus(size_t leg) const
    {
        return leg < m_LegStates.size() ? m_LegStates[leg].Status : EGroundQueryStatus::Unavailable;
    }

    const BodyBalanceOutput& FootIKModifier::GetBodyOutput() const
    {
        return m_BodyBalance.GetOutput();
    }

    bool TryParseFootIKSettings(JsonValue settings, const SkeletonResource& skeleton, FootIKSettings& out,
                                Procedural::PoseModifierConfigReport& report)
    {
        if (report.Error != Error::None)
        {
            return false;
        }
        if (!settings.IsValid())
        {
            return Fail(report, Error::MissingKey, Text("legs"));
        }
        const char* const keys[] = {"legs", "body", "ground", "plant", "land", "reapply"};
        if (!Keys(settings, keys, {}, report))
        {
            return false;
        }
        const auto legs = settings.FindMember("legs");
        const auto legsPath = Text("legs");
        if (!legs.IsValid())
        {
            return Fail(report, Error::MissingKey, legsPath);
        }
        if (!legs.IsArray())
        {
            return Fail(report, Error::TypeMismatch, legsPath);
        }
        if (legs.GetArraySize() < 1 || legs.GetArraySize() > 8)
        {
            return Fail(report, Error::OutOfRange, legsPath);
        }
        FootIKSettings candidate;
        const auto reapply = settings.FindMember("reapply");
        if (reapply.IsValid() && !reapply.IsBoolean())
        {
            return Fail(report, Error::TypeMismatch, Text("reapply"));
        }
        candidate.bReapply = reapply.AsBool();
        candidate.Legs.reserve(legs.GetArraySize());
        for (size_t i = 0; i < legs.GetArraySize(); ++i)
        {
            if (!ReadLeg(legs.GetArrayElement(i), skeleton, candidate, ElementPath(legsPath, i), report))
            {
                return false;
            }
        }
        if (!ReadBody(settings.FindMember("body"), skeleton, candidate.Body, report) ||
            !ReadGround(settings.FindMember("ground"), candidate.Ground, report) ||
            !ReadPlant(settings.FindMember("plant"), candidate, report) ||
            !ReadLand(settings.FindMember("land"), candidate.Land, report))
        {
            return false;
        }
        if (candidate.Body.bEnabled && candidate.Body.Chest != candidate.Body.Pelvis)
        {
            const auto& parents = skeleton.GetPoseRuntime().Parents;
            for (auto& leg : candidate.Legs)
            {
                leg.bFront = IsDescendant(parents, leg.Joints[0], candidate.Body.Chest);
            }
        }
        out = std::move(candidate);
        return true;
    }

    bool CreateFootIKModifier(const Procedural::PoseModifierCreateArgs& args,
                              Container::TSharedPtr<IPoseModifier>& out, Procedural::PoseModifierConfigReport& report)
    {
        FootIKSettings settings;
        if (!TryParseFootIKSettings(args.Settings, args.Skeleton, settings, report))
        {
            return false;
        }
        auto modifier = Container::MakeShared<FootIKModifier>(std::move(settings));
        const auto& body = modifier->m_Settings.Body;
        if (body.bEnabled)
        {
            const auto& parents = args.Skeleton.GetPoseRuntime().Parents;
            for (int32_t joint = body.Chest; joint != body.Pelvis; joint = parents[static_cast<size_t>(joint)])
            {
                modifier->m_PitchJoints.push_back(joint);
            }
            std::reverse(modifier->m_PitchJoints.begin(), modifier->m_PitchJoints.end());
        }
        out = std::move(modifier);
        return true;
    }

    PhysicsGroundQuerySettings MakePhysicsGroundQuerySettings(const FootIKGroundSettings& ground)
    {
        PhysicsGroundQuerySettings result;
        result.LayerMask = ground.LayerMask;
        result.MaxSlopeDeg = ground.MaxSlopeDeg;
        return result;
    }
} // namespace NorvesLib::Core::Animation
