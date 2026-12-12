// 撮影セッションの JSON を検査し、フレームの姿勢を補間して、撮影結果の manifest を書き出す。
#include "Rendering/CaptureSession.h"

#include "Container/Set.h"
#include "Input/CameraPath.h"
#include "Math/QuaternionUtils.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using Container::String;
        using Container::VariableArray;

        constexpr uint32_t MaxFrame = 1000000;
        constexpr uint32_t MaxCaptureFrames = 100000;
        constexpr float MaxFloat = std::numeric_limits<float>::max();

        constexpr struct
        {
            CaptureSessionPass Pass;
            const char* Name;
        } PassNames[] = {
            {CaptureSessionPass::Color, "color"},
            {CaptureSessionPass::DepthZ, "depth_z"},
            {CaptureSessionPass::DepthDistance, "depth_dist"},
            {CaptureSessionPass::NormalView, "normal_view"},
            {CaptureSessionPass::Mask, "mask"},
            {CaptureSessionPass::ObjectId, "object_id"}
        };

        struct CaptureKey
        {
            uint32_t Frame = 0;
            CaptureSessionPose Pose;
            Math::Quaternion Orientation;
            bool bHasRotation = false;
        };

        bool Fail(String& error, String message)
        {
            error = std::move(message);
            return false;
        }

        bool FailPathDirection(String& error, uint32_t frame)
        {
            char field[40];
            std::snprintf(field, sizeof(field), "camera_path（frame=%u）", frame);
            return Fail(error, String(field) + " の向きを求められません。");
        }

        template <size_t N>
        bool CheckObject(JsonValue object, const char* field, const char* const (&keys)[N], String& error)
        {
            if (!object.IsObject())
            {
                return Fail(error, String(field) + " はオブジェクトで指定してください。");
            }
            bool seen[N]{};
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const String& name = object.GetMemberName(i);
                const auto key = std::find(keys, keys + N, name);
                if (key == keys + N)
                {
                    return Fail(error, String(field) + " に未知のキーがあります: " + name);
                }
                const size_t index = static_cast<size_t>(key - keys);
                if (seen[index])
                {
                    return Fail(error, String(field) + " に重複したキーがあります: " + name);
                }
                seen[index] = true;
            }
            return true;
        }

        template <typename UInt>
        bool ReadUnsigned(JsonValue value, uint32_t min, uint32_t max, UInt& out)
        {
            const double number = value.AsNumber();
            if (!value.IsIntegerLiteral() || !std::isfinite(number) || number < min || number > max)
            {
                return false;
            }
            out = static_cast<UInt>(number);
            return true;
        }

        bool ReadFloat(JsonValue value, double min, double max, float& out)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || number < min || number > max)
            {
                return false;
            }
            out = static_cast<float>(number);
            return true;
        }

        bool ReadClipRange(JsonValue value, float& nearPlane, float& farPlane)
        {
            return ReadFloat(value.FindMember("near"), 0.0, MaxFloat, nearPlane) &&
                   ReadFloat(value.FindMember("far"), 0.0, MaxFloat, farPlane) &&
                   nearPlane > 0.0f && nearPlane < farPlane;
        }

        bool ReadResolution(JsonValue value, CaptureSessionPlan& plan, String& error)
        {
            if (!CheckObject(value, "resolution", {"width", "height"}, error))
            {
                return false;
            }
            if (!ReadUnsigned(value.FindMember("width"), 64, 7680, plan.Width) ||
                !ReadUnsigned(value.FindMember("height"), 64, 4320, plan.Height))
            {
                return Fail(error, "resolution.width は 64〜7680、height は 64〜4320 の整数で指定してください。");
            }
            return true;
        }

        bool ReadPasses(JsonValue value, CaptureSessionPlan& plan, String& error)
        {
            if (!value.IsArray() || value.GetArraySize() == 0)
            {
                return Fail(error, "passes は 1 つ以上の pass 名を含む配列で指定してください。");
            }
            for (size_t index = 0; index < value.GetArraySize(); ++index)
            {
                const JsonValue element = value.GetArrayElement(index);
                if (!element.IsString())
                {
                    return Fail(error, "passes の要素は文字列で指定してください。");
                }
                const String& name = element.AsString();
                const auto entry = std::find_if(std::begin(PassNames), std::end(PassNames),
                                                [&name](const auto& candidate) { return name == candidate.Name; });
                if (entry == std::end(PassNames))
                {
                    return Fail(error, String("passes に未知の名前があります: ") + name);
                }
                if (HasCaptureSessionPass(plan, entry->Pass))
                {
                    return Fail(error, String("passes に重複した名前があります: ") + name);
                }
                plan.Passes.push_back(entry->Pass);
            }
            return true;
        }

        bool ReadDepth(JsonValue value, CaptureSessionPlan& plan, String& error)
        {
            if (!CheckObject(value, "depth", {"mapping", "near", "far"}, error))
            {
                return false;
            }
            const String& mapping = value.FindMember("mapping").AsString();
            for (const auto candidate : {AovDepthPngMapping::Log, AovDepthPngMapping::Inverse, AovDepthPngMapping::Linear})
            {
                if (mapping == GetAovDepthPngMappingName(candidate))
                {
                    plan.DepthMapping = candidate;
                    if (!ReadClipRange(value, plan.DepthNearMeters, plan.DepthFarMeters))
                    {
                        return Fail(error, "depth.near と depth.far は有限の正の数で、near < far としてください。");
                    }
                    return true;
                }
            }
            return Fail(error, "depth.mapping は log、inverse、linear のいずれかを指定してください。");
        }

        bool ReadOptionalSettings(JsonValue root, CaptureSessionPlan& plan, String& error)
        {
            const JsonValue depth = root.FindMember("depth");
            if (depth.IsValid() && !ReadDepth(depth, plan, error))
            {
                return false;
            }
            const JsonValue exposure = root.FindMember("exposure");
            if (exposure.IsValid())
            {
                if (!CheckObject(exposure, "exposure", {"ev100"}, error))
                {
                    return false;
                }
                if (!ReadFloat(exposure.FindMember("ev100"), -10.0, 30.0, plan.ExposureEv100))
                {
                    return Fail(error, "exposure.ev100 は −10〜30 の有限の数で指定してください。");
                }
                plan.bHasExposureEv100 = true;
            }
            const JsonValue pathTracing = root.FindMember("pathTracing");
            if (pathTracing.IsValid())
            {
                if (!CheckObject(pathTracing, "pathTracing", {"minSamples"}, error))
                {
                    return false;
                }
                if (!ReadUnsigned(pathTracing.FindMember("minSamples"), 1, 1048576, plan.MinimumPathTracingSamples))
                {
                    return Fail(error, "pathTracing.minSamples は 1〜1048576 の整数で指定してください。");
                }
            }
            const JsonValue settle = root.FindMember("settleFrames");
            if (settle.IsValid() && !ReadUnsigned(settle, 1, 100000, plan.SettleRenderedFrames))
            {
                return Fail(error, "settleFrames は 1〜100000 の整数で指定してください。");
            }
            const JsonValue viewSettle = root.FindMember("viewSettleFrames");
            if (viewSettle.IsValid() && !ReadUnsigned(viewSettle, 0, 100000, plan.ViewSettleRenderedFrames))
            {
                return Fail(error, "viewSettleFrames は 0〜100000 の整数で指定してください。");
            }
            return true;
        }

        bool ReadViews(JsonValue views, CaptureSessionPlan& plan, String& error)
        {
            const size_t count = views.GetArraySize();
            if (count == 0 || count - 1 > std::numeric_limits<uint32_t>::max())
            {
                return Fail(error, "camera の視点名の数が範囲外です。");
            }
            const auto compareNames = [](const String* lhs, const String* rhs)
            {
                return std::lexicographical_compare(lhs->begin(), lhs->end(), rhs->begin(), rhs->end());
            };
            Container::Set<const String*, decltype(compareNames)> seen;
            plan.Frames.reserve(count);
            for (size_t index = 0; index < count; ++index)
            {
                const String& name = views.GetArrayElement(index).AsString();
                if (name.empty())
                {
                    return Fail(error, "camera の視点名は空でない文字列で指定してください。");
                }
                if (!seen.insert(&name).second)
                {
                    return Fail(error, String("camera に重複した視点名があります: ") + name);
                }
                CaptureSessionFrame& frame = plan.Frames.emplace_back();
                frame.Frame = static_cast<uint32_t>(index);
                frame.ViewName = name;
            }
            return true;
        }

        template <size_t N>
        bool ReadComponents(JsonValue value, double (&out)[N])
        {
            if (!value.IsArray() || value.GetArraySize() != N)
            {
                return false;
            }
            for (size_t i = 0; i < N; ++i)
            {
                const JsonValue element = value.GetArrayElement(i);
                const double number = element.AsNumber();
                if (!element.IsNumber() || !std::isfinite(number))
                {
                    return false;
                }
                out[i] = number;
            }
            return true;
        }

        bool StorePoint(const double (&point)[3], float (&out)[3])
        {
            for (size_t i = 0; i < 3; ++i)
            {
                if (!std::isfinite(point[i]) || std::abs(point[i]) > MaxFloat)
                {
                    return false;
                }
                out[i] = static_cast<float>(point[i]);
            }
            return true;
        }

        bool SetPoseBasis(Math::Vector3 forward, const Math::Vector3& upReference, CaptureSessionPose& pose)
        {
            const float forwardLength = forward.Length();
            if (!std::isfinite(forwardLength) || forwardLength == 0.0f)
            {
                return false;
            }
            forward /= forwardLength;

            // 二重外積で参照の上方向から前方向の成分を除く。
            Math::Vector3 up = Math::Vector3::Cross(Math::Vector3::Cross(forward, upReference), forward);
            const float upLength = up.Length();
            if (!std::isfinite(upLength) || upLength == 0.0f)
            {
                return false;
            }
            up /= upLength;
            const Math::Vector3 right = Math::Vector3::Cross(forward, up);

            pose.Forward[0] = forward.x;
            pose.Forward[1] = forward.y;
            pose.Forward[2] = forward.z;
            pose.Up[0] = up.x;
            pose.Up[1] = up.y;
            pose.Up[2] = up.z;
            pose.Right[0] = right.x;
            pose.Right[1] = right.y;
            pose.Right[2] = right.z;
            return true;
        }

        bool SetTargetBasis(CaptureSessionPose& pose)
        {
            // float の座標差や、その二乗があふれないように double で単位長にする。
            const double dx = static_cast<double>(pose.Target[0]) - pose.Position[0];
            const double dy = static_cast<double>(pose.Target[1]) - pose.Position[1];
            const double dz = static_cast<double>(pose.Target[2]) - pose.Position[2];
            const double length = std::hypot(dx, dy, dz);
            if (!std::isfinite(length) || length == 0.0)
            {
                return false;
            }

            const Math::Vector3 forward(static_cast<float>(dx / length), static_cast<float>(dy / length),
                                        static_cast<float>(dz / length));
            Math::Vector3 upReference = Math::Vector3::Up;
            if (std::abs(forward.y) > 0.9999f)
            {
                // 極の近くでは yaw 0 で真下・真上を向いたときの上方向を使う。
                upReference = Math::Vector3(0.0f, 0.0f, forward.y < 0.0f ? 1.0f : -1.0f);
            }
            return SetPoseBasis(forward, upReference, pose);
        }

        bool SetRotationBasis(const Math::Quaternion& orientation, CaptureSessionPose& pose)
        {
            return SetPoseBasis(orientation * Math::Vector3::Forward, orientation * Math::Vector3::Up, pose);
        }

        bool SetForwardTarget(CaptureSessionPose& pose)
        {
            const double target[3] = {
                static_cast<double>(pose.Position[0]) + pose.Forward[0],
                static_cast<double>(pose.Position[1]) + pose.Forward[1],
                static_cast<double>(pose.Position[2]) + pose.Forward[2]};
            return StorePoint(target, pose.Target);
        }

        bool ReadRotation(JsonValue value, Math::Quaternion& orientation, String& error)
        {
            double rotation[4];
            if (!ReadComponents(value, rotation))
            {
                return Fail(error, "rotation は有限の数 4 つで指定してください。");
            }

            double scale = 0.0;
            for (double component : rotation)
            {
                scale = std::max(scale, std::abs(component));
            }
            if (scale == 0.0)
            {
                return Fail(error, "rotation の長さは 1e-6 より大きくしてください。");
            }
            // 最大成分で割ってから長さを求め、元の成分の二乗があふれないようにする。
            double squaredLength = 0.0;
            for (double& component : rotation)
            {
                component /= scale;
                squaredLength += component * component;
            }
            const double length = std::sqrt(squaredLength);
            if (scale <= 1e-6 / length)
            {
                return Fail(error, "rotation の長さは 1e-6 より大きくしてください。");
            }
            orientation = Math::Quaternion{
                static_cast<float>(rotation[0] / length), static_cast<float>(rotation[1] / length),
                static_cast<float>(rotation[2] / length), static_cast<float>(rotation[3] / length)};
            return true;
        }

        bool ReadKeyPose(JsonValue value, CaptureKey& key, String& error)
        {
            CaptureSessionPose& pose = key.Pose;
            double position[3];
            if (!ReadComponents(value.FindMember("position"), position) || !StorePoint(position, pose.Position))
            {
                return Fail(error, "position は座標として表現できる有限の数 3 つで指定してください。");
            }
            const JsonValue target = value.FindMember("target");
            const JsonValue rotation = value.FindMember("rotation");
            if (target.IsValid() == rotation.IsValid())
            {
                return Fail(error, "target と rotation のどちらか一方を指定してください。");
            }
            key.bHasRotation = rotation.IsValid();
            if (target.IsValid())
            {
                double point[3];
                if (!ReadComponents(target, point) || !StorePoint(point, pose.Target))
                {
                    return Fail(error, "target は座標として表現できる有限の数 3 つで指定してください。");
                }
                if (std::hypot(point[0] - position[0], point[1] - position[1], point[2] - position[2]) < 1e-4)
                {
                    return Fail(error, "target は position から 1e-4 m 以上離してください。");
                }
            }
            else if (!ReadRotation(rotation, key.Orientation, error))
            {
                return false;
            }
            if (!ReadFloat(value.FindMember("fovDeg"), 1.0, 179.0, pose.FieldOfViewDegrees))
            {
                return Fail(error, "fovDeg は 1〜179 の有限の数で指定してください。");
            }
            if (!ReadClipRange(value, pose.NearPlane, pose.FarPlane))
            {
                return Fail(error, "near と far は有限の正の数で、near < far としてください。");
            }

            const JsonValue aperture = value.FindMember("aperture");
            pose.bHasAperture = aperture.IsValid();
            if (pose.bHasAperture &&
                (!ReadFloat(aperture, 0.0, MaxFloat, pose.Aperture) || pose.Aperture <= 0.0f))
            {
                return Fail(error, "aperture は有限の正の数で指定してください。");
            }
            const JsonValue focus = value.FindMember("focus");
            pose.bHasFocus = focus.IsValid();
            if (pose.bHasFocus && !ReadFloat(focus, 0.0, MaxFloat, pose.FocusDistance))
            {
                return Fail(error, "focus は 0 以上の有限の数で指定してください。");
            }
            return true;
        }

        bool ReadKeys(JsonValue frames, VariableArray<CaptureKey>& keys, String& error)
        {
            const size_t count = frames.GetArraySize();
            keys.reserve(std::min(count, static_cast<size_t>(MaxCaptureFrames)));
            for (size_t index = 0; index < count; ++index)
            {
                const JsonValue value = frames.GetArrayElement(index);
                char field[80];
                std::snprintf(field, sizeof(field), "camera.camera_path.frames[%zu]", index);
                if (!CheckObject(value, field,
                                 {"frame", "position", "target", "rotation", "fovDeg", "near", "far", "aperture", "focus"},
                                 error))
                {
                    return false;
                }
                CaptureKey key;
                if (!ReadUnsigned(value.FindMember("frame"), 0, MaxFrame, key.Frame))
                {
                    return Fail(error, String(field) + " の frame は 0〜1000000 の整数で指定してください。");
                }
                std::snprintf(field, sizeof(field), "camera.camera_path.frames[%zu]（frame=%u）", index, key.Frame);
                if (!keys.empty())
                {
                    if (key.Frame == keys.back().Frame)
                    {
                        return Fail(error, String(field) + " の frame は直前のキーと重複しています。");
                    }
                    if (key.Frame < keys.back().Frame)
                    {
                        return Fail(error, String(field) + " の frame は直前のキーと逆順です。");
                    }
                    if (key.Frame - keys.front().Frame + 1 > MaxCaptureFrames)
                    {
                        return Fail(error, String(field) + " までの撮影フレーム数が 100000 を超えています。");
                    }
                }
                String poseError;
                if (!ReadKeyPose(value, key, poseError))
                {
                    return Fail(error, String(field) + " の " + poseError);
                }
                if (!keys.empty())
                {
                    if (key.Pose.bHasAperture != keys.front().Pose.bHasAperture)
                    {
                        return Fail(error, String(field) + " の aperture の有無を最初のキーと揃えてください。");
                    }
                    if (key.Pose.bHasFocus != keys.front().Pose.bHasFocus)
                    {
                        return Fail(error, String(field) + " の focus の有無を最初のキーと揃えてください。");
                    }
                }
                if (key.bHasRotation)
                {
                    if (!SetRotationBasis(key.Orientation, key.Pose))
                    {
                        return FailPathDirection(error, key.Frame);
                    }
                    if (!SetForwardTarget(key.Pose))
                    {
                        return Fail(error, String(field) + " の rotation から求めた注視点が座標の表現範囲外です。");
                    }
                }
                else
                {
                    if (!SetTargetBasis(key.Pose))
                    {
                        return FailPathDirection(error, key.Frame);
                    }
                    const Math::Vector3 forward(key.Pose.Forward[0], key.Pose.Forward[1], key.Pose.Forward[2]);
                    const Math::Vector3 up(key.Pose.Up[0], key.Pose.Up[1], key.Pose.Up[2]);
                    key.Orientation = Math::QuaternionUtils::Normalize(Math::QuaternionUtils::LookRotation(forward, up));
                }
                keys.push_back(key);
            }
            return true;
        }

        void InterpolateOptics(const CaptureSessionPose& from, const CaptureSessionPose& to, float t,
                               CaptureSessionPose& pose)
        {
            pose.FieldOfViewDegrees = std::lerp(from.FieldOfViewDegrees, to.FieldOfViewDegrees, t);
            pose.NearPlane = std::lerp(from.NearPlane, to.NearPlane, t);
            pose.FarPlane = std::lerp(from.FarPlane, to.FarPlane, t);
            pose.Aperture = std::lerp(from.Aperture, to.Aperture, t);
            pose.FocusDistance = std::lerp(from.FocusDistance, to.FocusDistance, t);
        }

        bool BuildPathFrames(const VariableArray<CaptureKey>& keys, CaptureSessionPlan& plan, String& error)
        {
            const uint32_t lastFrame = keys.back().Frame;
            double secondsPerFrame = 1.0 / static_cast<double>(plan.Fps);
            VariableArray<Input::CameraPathKey> pathKeys;
            if (plan.Interpolation == CaptureSessionInterpolation::CatmullRom)
            {
                // 秒が float の範囲を超える場合は、全時刻を同じ倍率で縮める。補間の形は変わらない。
                if (lastFrame * secondsPerFrame > MaxFloat)
                {
                    secondsPerFrame = 1.0;
                }
                pathKeys.reserve(keys.size());
                for (const CaptureKey& key : keys)
                {
                    Input::CameraPathKey& pathKey = pathKeys.emplace_back();
                    pathKey.Time = static_cast<float>(key.Frame * secondsPerFrame);
                    std::copy_n(key.Pose.Position, 3, pathKey.Position);
                    std::copy_n(key.Pose.Target, 3, pathKey.Target);
                }
            }

            plan.Frames.reserve(lastFrame - keys.front().Frame + 1);
            Input::CameraPath path;
            size_t segment = 0;
            size_t pathSegment = keys.size();
            for (uint32_t frame = keys.front().Frame; frame <= lastFrame; ++frame)
            {
                while (segment + 1 < keys.size() && keys[segment + 1].Frame <= frame)
                {
                    ++segment;
                }
                const CaptureKey& from = keys[segment];
                CaptureSessionFrame& record = plan.Frames.emplace_back();
                record.Frame = frame;
                record.bHasPose = true;
                record.Pose = from.Pose;
                CaptureSessionPose& pose = record.Pose;
                if (frame != from.Frame)
                {
                    const CaptureKey& to = keys[segment + 1];
                    const float t = static_cast<float>(frame - from.Frame) / static_cast<float>(to.Frame - from.Frame);
                    InterpolateOptics(from.Pose, to.Pose, t, pose);
                    if (pathKeys.empty())
                    {
                        for (size_t axis = 0; axis < 3; ++axis)
                        {
                            pose.Position[axis] = std::lerp(from.Pose.Position[axis], to.Pose.Position[axis], t);
                            pose.Target[axis] = std::lerp(from.Pose.Target[axis], to.Pose.Target[axis], t);
                        }
                    }
                    else
                    {
                        if (pathSegment != segment)
                        {
                            // 接線に必要な両隣までを借り、毎フレーム先頭から区間を探す処理を避ける。
                            const size_t first = segment == 0 ? 0 : segment - 1;
                            const size_t end = std::min(segment + 3, pathKeys.size());
                            if (!path.Set(pathKeys.data() + first, end - first, false, 0.0f))
                            {
                                return Fail(error, "camera_path の補間区間を設定できません。");
                            }
                            pathSegment = segment;
                        }
                        Math::Vector3 position;
                        Math::Vector3 target;
                        if (!path.Evaluate(static_cast<float>(frame * secondsPerFrame), position, target))
                        {
                            return Fail(error, "camera_path の位置と注視点を補間できません。");
                        }
                        pose.Position[0] = position.x;
                        pose.Position[1] = position.y;
                        pose.Position[2] = position.z;
                        pose.Target[0] = target.x;
                        pose.Target[1] = target.y;
                        pose.Target[2] = target.z;
                    }

                    if (from.bHasRotation || to.bHasRotation)
                    {
                        const Math::Quaternion orientation =
                            Math::QuaternionUtils::Slerp(from.Orientation, to.Orientation, t);
                        if (!SetRotationBasis(orientation, pose) || !SetForwardTarget(pose))
                        {
                            return FailPathDirection(error, frame);
                        }
                    }
                    else if (!SetTargetBasis(pose))
                    {
                        return FailPathDirection(error, frame);
                    }
                }
            }
            return true;
        }

        bool ReadCamera(JsonValue camera, CaptureSessionPlan& plan, String& error)
        {
            if (camera.IsArray())
            {
                return ReadViews(camera, plan, error);
            }
            if (!CheckObject(camera, "camera", {"camera_path"}, error))
            {
                return false;
            }
            const JsonValue path = camera.FindMember("camera_path");
            if (!CheckObject(path, "camera.camera_path", {"fps", "interpolation", "frames"}, error))
            {
                return false;
            }
            if (!ReadFloat(path.FindMember("fps"), 0.0, 1000.0, plan.Fps) || plan.Fps <= 0.0f)
            {
                return Fail(error, "camera_path.fps は 0 より大きく 1000 以下の有限の数で指定してください。");
            }
            const String& interpolation = path.FindMember("interpolation").AsString();
            if (interpolation == "linear")
            {
                plan.Interpolation = CaptureSessionInterpolation::Linear;
            }
            else if (interpolation == "catmull-rom")
            {
                plan.Interpolation = CaptureSessionInterpolation::CatmullRom;
            }
            else
            {
                return Fail(error, "camera_path.interpolation は linear か catmull-rom を指定してください。");
            }
            const JsonValue frames = path.FindMember("frames");
            const size_t minimumKeys = plan.Interpolation == CaptureSessionInterpolation::Linear ? 1 : 2;
            if (!frames.IsArray() || frames.GetArraySize() < minimumKeys)
            {
                return Fail(error, "camera_path.frames は配列で、linear は 1 キー以上、catmull-rom は 2 キー以上を指定してください。");
            }
            plan.bCameraPath = true;
            VariableArray<CaptureKey> keys;
            return ReadKeys(frames, keys, error) && BuildPathFrames(keys, plan, error);
        }

        void WriteFloat(JsonWriter& writer, const char* key, float value)
        {
            // JsonWriter の精度は float の往復に必要な 9 桁以上を確保する。
            if (std::isfinite(value))
            {
                writer.WriteNumber(key, value);
            }
            else
            {
                writer.WriteNull(key);
            }
        }

        void WriteVector(JsonWriter& writer, const char* key, const float (&vector)[3])
        {
            writer.BeginArray(key);
            for (const float component : vector)
            {
                if (std::isfinite(component))
                {
                    writer.WriteNumberElement(component);
                }
                else
                {
                    writer.WriteNullElement();
                }
            }
            writer.EndArray();
        }

        void WriteFrameRecord(JsonWriter& writer, const CaptureSessionFrameRecord& record)
        {
            writer.BeginObject();
            writer.WriteUInt64("frame", record.Frame);
            writer.WriteString("stem", record.Stem);
            if (record.ViewName.empty())
            {
                writer.WriteNull("view");
            }
            else
            {
                writer.WriteString("view", record.ViewName);
            }
            writer.BeginObject("camera");
            WriteVector(writer, "position", record.Position);
            WriteVector(writer, "forward", record.Forward);
            WriteVector(writer, "up", record.Up);
            WriteVector(writer, "right", record.Right);
            WriteFloat(writer, "fovDeg", record.FieldOfViewDegrees);
            WriteFloat(writer, "aspect", record.AspectRatio);
            WriteFloat(writer, "near", record.NearPlane);
            WriteFloat(writer, "far", record.FarPlane);
            WriteFloat(writer, "aperture", record.Aperture);
            WriteFloat(writer, "focus", record.FocusDistance);
            WriteFloat(writer, "ev100", record.EV100);
            writer.EndObject();
            writer.WriteUInt64("width", record.Width);
            writer.WriteUInt64("height", record.Height);
            writer.WriteUInt64("pathTracingSamples", record.PathTracingSamples);
            writer.BeginArray("files");
            for (const CaptureSessionFileRecord& file : record.Files)
            {
                writer.BeginObject();
                writer.WriteString("pass", file.Pass);
                writer.WriteString("file", file.File);
                if (!file.Channel.empty())
                {
                    writer.WriteString("channel", file.Channel);
                }
                writer.EndObject();
            }
            writer.EndArray();
            if (record.bHasObjectTable)
            {
                WriteAovObjectTableJson(writer, "objects", record.ObjectIds, record.ObjectNames);
            }
            writer.EndObject();
        }
    } // namespace

    bool ParseCaptureSessionJson(Container::Span<const uint8_t> utf8, CaptureSessionPlan& outPlan,
                                 Container::String& outError)
    {
        if (utf8.size() >= 3 && utf8[0] == 0xEF && utf8[1] == 0xBB && utf8[2] == 0xBF)
        {
            utf8 = utf8.subspan(3);
        }
        JsonDocument document;
        if (!JsonDocument::TryParseUtf8(utf8, document))
        {
            return Fail(outError, "撮影セッションの JSON を解析できません。JSON の構文と UTF-8 表現を確認してください。");
        }
        const JsonValue root = document.GetRoot();
        if (!CheckObject(root, "capture-session",
                         {"output", "resolution", "passes", "depth", "exposure", "pathTracing",
                          "settleFrames", "viewSettleFrames", "camera"},
                         outError))
        {
            return false;
        }
        const String& output = root.FindMember("output").AsString();
        if (output.empty())
        {
            return Fail(outError, "output は空でない文字列で指定してください。");
        }

        CaptureSessionPlan plan;
        plan.OutputDirectory = output;
        if (!ReadResolution(root.FindMember("resolution"), plan, outError) ||
            !ReadPasses(root.FindMember("passes"), plan, outError) ||
            !ReadOptionalSettings(root, plan, outError) ||
            !ReadCamera(root.FindMember("camera"), plan, outError))
        {
            return false;
        }
        outPlan = std::move(plan);
        outError.clear();
        return true;
    }

    bool LoadCaptureSessionFile(const Container::String& path, CaptureSessionPlan& outPlan, Container::String& outError)
    {
        VariableArray<uint8_t> bytes;
        const auto result = Platform::ReadFileBytes(path, bytes);
        if (!result.bSuccess)
        {
            return Fail(outError, String("撮影セッションを読み込めません。") + result.Message);
        }
        return ParseCaptureSessionJson(bytes, outPlan, outError);
    }

    bool HasCaptureSessionPass(const CaptureSessionPlan& plan, CaptureSessionPass pass)
    {
        return std::find(plan.Passes.begin(), plan.Passes.end(), pass) != plan.Passes.end();
    }

    const char* GetCaptureSessionPassName(CaptureSessionPass pass)
    {
        for (const auto& entry : PassNames)
        {
            if (entry.Pass == pass)
            {
                return entry.Name;
            }
        }
        return "";
    }

    AovExportOptions MakeCaptureSessionAovExportOptions(const CaptureSessionPlan& plan)
    {
        AovExportOptions options;
        options.bDepthZ = HasCaptureSessionPass(plan, CaptureSessionPass::DepthZ);
        options.bDepthDistance = HasCaptureSessionPass(plan, CaptureSessionPass::DepthDistance);
        options.bNormalView = HasCaptureSessionPass(plan, CaptureSessionPass::NormalView);
        options.bMask = HasCaptureSessionPass(plan, CaptureSessionPass::Mask);
        options.bObjectId = HasCaptureSessionPass(plan, CaptureSessionPass::ObjectId);
        options.DepthPngMapping = plan.DepthMapping;
        options.DepthNearMeters = plan.DepthNearMeters;
        options.DepthFarMeters = plan.DepthFarMeters;
        return options;
    }

    Container::String FormatCaptureSessionFrameStem(uint32_t frame)
    {
        char stem[11];
        std::snprintf(stem, sizeof(stem), "%04u", frame);
        return stem;
    }

    bool WriteCaptureSessionManifest(const Container::String& path, const CaptureSessionPlan& plan,
                                     const CaptureSessionManifestInfo& info,
                                     const Container::VariableArray<CaptureSessionFrameRecord>& frames,
                                     Container::String& outError)
    {
        JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteUInt64("version", 1);
        writer.WriteString("scene", info.SceneId);
        writer.WriteString("session", info.SessionPath);
        writer.BeginArray("arguments");
        for (const String& argument : info.Arguments)
        {
            writer.WriteStringElement(argument);
        }
        writer.EndArray();
        writer.WriteString("output", plan.OutputDirectory);
        writer.BeginObject("resolution");
        writer.WriteUInt64("width", plan.Width);
        writer.WriteUInt64("height", plan.Height);
        writer.EndObject();
        writer.BeginArray("passes");
        for (CaptureSessionPass pass : plan.Passes)
        {
            writer.WriteStringElement(GetCaptureSessionPassName(pass));
        }
        writer.EndArray();
        writer.BeginObject("depth");
        writer.WriteString("mapping", GetAovDepthPngMappingName(plan.DepthMapping));
        WriteFloat(writer, "near", plan.DepthNearMeters);
        WriteFloat(writer, "far", plan.DepthFarMeters);
        writer.EndObject();
        writer.BeginObject("exposure");
        writer.WriteString("mode", "manual");
        if (plan.bHasExposureEv100)
        {
            WriteFloat(writer, "ev100", plan.ExposureEv100);
        }
        else
        {
            writer.WriteNull("ev100");
        }
        writer.EndObject();
        writer.WriteString("renderer", info.Renderer);
        writer.BeginObject("pathTracing");
        writer.WriteString("debugOutput", info.PathTracingDebugOutput);
        writer.WriteUInt64("minSamples", plan.MinimumPathTracingSamples);
        writer.EndObject();
        writer.BeginObject("camera");
        writer.WriteString("mode", plan.bCameraPath ? "camera_path" : "views");
        if (plan.bCameraPath)
        {
            WriteFloat(writer, "fps", plan.Fps);
            writer.WriteString("interpolation",
                               plan.Interpolation == CaptureSessionInterpolation::CatmullRom ? "catmull-rom" : "linear");
        }
        writer.EndObject();
        writer.WriteUInt64("settleFrames", plan.SettleRenderedFrames);
        writer.WriteUInt64("viewSettleFrames", plan.ViewSettleRenderedFrames);
        if (HasCaptureSessionPass(plan, CaptureSessionPass::ObjectId))
        {
            writer.BeginObject("objectId");
            writer.WriteString("encoding", AOV_OBJECT_ID_ENCODING);
            writer.WriteUInt64("emptyValue", 0);
            writer.WriteUInt64("maxId", AOV_OBJECT_ID_MAX);
            writer.WriteString("table", "frames[].objects");
            writer.EndObject();
        }
        writer.WriteUInt64("frameCount", frames.size());
        writer.BeginArray("frames");
        for (const CaptureSessionFrameRecord& frame : frames)
        {
            WriteFrameRecord(writer, frame);
        }
        writer.EndArray();
        writer.EndObject();

        if (!writer.IsComplete())
        {
            return Fail(outError, "撮影結果の manifest JSON を組み立てられません。");
        }
        const String json = writer.ToString();
        const auto result = Platform::WriteFileAtomic(path, {reinterpret_cast<const uint8_t*>(json.data()), json.size()},
                                                       false);
        if (!result.bSuccess)
        {
            return Fail(outError, String("撮影結果の manifest を書き出せません。") + result.Message);
        }
        outError.clear();
        return true;
    }

} // namespace NorvesLib::Core::Rendering
