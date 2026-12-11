// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_api.h"

#include "posedrive_async_build.h"
#include "posedrive_database_builder.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <system_error>
#include <utility>

namespace AE::PoseDrive::Api {

namespace {

[[nodiscard]] Native::Quantization QuantizationOf(const std::string& name) noexcept {
    if (name == "float16") {
        return Native::Quantization::Float16;
    }
    return name == "uint8" ? Native::Quantization::UInt8 : Native::Quantization::Float32;
}

[[nodiscard]] IndexChoice IndexOf(const std::string& name) noexcept {
    if (name == "linear") {
        return IndexChoice::Linear;
    }
    if (name == "kd") {
        return IndexChoice::KdTree;
    }
    return name == "vp" ? IndexChoice::VpTree : IndexChoice::Auto;
}

[[nodiscard]] BuildState StateOf(const JobState state) noexcept {
    switch (state) {
    case JobState::Pending:
        return BuildState::Pending;
    case JobState::Running:
        return BuildState::Running;
    case JobState::Succeeded:
        return BuildState::Succeeded;
    case JobState::Failed:
        return BuildState::Failed;
    case JobState::Cancelled:
        return BuildState::Cancelled;
    }
    return BuildState::Failed;
}

class Build final : public IBuild {
public:
    Build(std::shared_ptr<DatabaseBuildJob> job, std::filesystem::path output, std::vector<std::string> names)
        : m_job(std::move(job)), m_output(std::move(output)), m_names(std::move(names)) {}
    ~Build() override {
        // The job owns its inputs. Closing a tab requests cancellation without joining it
        // on the UI thread; plugin shutdown still joins every worker.
        if (m_job && !m_taken) m_job->Cancel();
    }
    [[nodiscard]] BuildProgress Progress() const override {
        const JobProgress progress = m_job->Progress();
        return BuildProgress{StateOf(progress.state), progress.clipsDone, progress.clipsTotal};
    }
    [[nodiscard]] bool IsFinished() const override {
        return m_job->IsFinished();
    }
    void Cancel() noexcept override {
        m_cancelled.store(true, std::memory_order_relaxed);
        m_job->Cancel();
    }
    void Wait() override {
        m_job->Wait();
    }
    [[nodiscard]] bool Finish(BuildReport& report) override {
        if (m_taken || !m_job->IsFinished()) {
            return false;
        }
        BuildResult result;
        PoseDatabase database;
        bool upToDate = false;
        if (!m_job->Take(result, database, &upToDate)) {
            return false;
        }
        m_taken = true;
        report = {};
        if (m_cancelled.load(std::memory_order_relaxed)) {
            report.message = "The build was cancelled. No database was replaced.";
            return true;
        }
        if (!result.IsOk()) {
            report.message = result.message.empty() ? "The build failed." : result.message;
            if (result.clipIndex >= 0 && static_cast<std::size_t>(result.clipIndex) < m_names.size()) {
                const auto& name = m_names[static_cast<std::size_t>(result.clipIndex)];
                if (!name.empty()) report.message = name + ": " + report.message;
            }
            if (result.code == BuildCode::ClipNotConformed) report.message += " Retarget and save the clip, or exclude it.";
            return true;
        }
        if (upToDate) {
            report.ok = true;
            report.upToDate = true;
            report.poses = static_cast<std::uint32_t>(database.SampleCount());
            report.dimensions = static_cast<std::uint32_t>(database.Dimensions());
            return true;
        }
        std::filesystem::path temporary = m_output;
        temporary += ".tmp";
        if (const DatabaseResult saved = database.Save(temporary); !saved.IsOk()) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            report.message = saved.message;
            return true;
        }
        std::error_code error;
        if (m_cancelled.load(std::memory_order_relaxed)) {
            std::filesystem::remove(temporary, error);
            report.message = "The build was cancelled. No database was replaced.";
            return true;
        }
        std::filesystem::rename(temporary, m_output, error);
        if (error) {
            std::filesystem::remove(temporary, error);
            report.message = "Could not write " + m_output.filename().string() + ".";
            return true;
        }
        report.ok = true;
        report.poses = static_cast<std::uint32_t>(database.SampleCount());
        report.dimensions = static_cast<std::uint32_t>(database.Dimensions());
        report.droppedSamples = result.droppedSamples;
        return true;
    }

private:
    std::shared_ptr<DatabaseBuildJob> m_job;
    std::filesystem::path m_output;
    std::vector<std::string> m_names;
    std::atomic<bool> m_cancelled{false};
    bool m_taken = false;
};

} // namespace

const std::vector<std::string>& QuantizationNames() {
    static const std::vector<std::string> names{"float32", "float16", "uint8"};
    return names;
}

const std::vector<std::string>& IndexNames() {
    static const std::vector<std::string> names{"auto", "linear", "kd", "vp"};
    return names;
}

PoseSchema MakeStarterSchema() {
    PoseSchema schema;
    schema.id = "humanoid-locomotion";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    schema.tags = {"locomotion", "idle", "turn", "start", "stop", "loop"};
    const auto joint = [](const char* id, const ChannelKind kind, const char* name, const float weight) {
        FeatureChannel channel;
        channel.id = id;
        channel.kind = kind;
        channel.joint = name;
        channel.weight = weight;
        return channel;
    };
    const auto trajectory = [](const char* id, const ChannelKind kind, const float weight) {
        FeatureChannel channel;
        channel.id = id;
        channel.kind = kind;
        channel.offsetsSeconds = {0.2F, 0.4F, 0.6F};
        channel.weight = weight;
        return channel;
    };
    FeatureChannel rootVelocity;
    rootVelocity.id = "root-velocity";
    rootVelocity.kind = ChannelKind::RootVelocity;
    rootVelocity.weight = 1.5F;
    schema.channels = {joint("left-foot-position", ChannelKind::JointPosition, "LeftFoot", 1.0F),
                       joint("right-foot-position", ChannelKind::JointPosition, "RightFoot", 1.0F),
                       joint("head-position", ChannelKind::JointPosition, "Head", 0.5F),
                       joint("left-foot-velocity", ChannelKind::JointVelocity, "LeftFoot", 0.75F),
                       joint("right-foot-velocity", ChannelKind::JointVelocity, "RightFoot", 0.75F),
                       rootVelocity,
                       trajectory("future-position", ChannelKind::TrajectoryPosition, 2.0F),
                       trajectory("future-facing", ChannelKind::TrajectoryFacing, 1.0F)};
    return schema;
}

std::shared_ptr<IBuild> StartBuild(BuildRequest request) {
    if (request.clips.empty()) {
        return nullptr;
    }
    std::vector<AsyncClip> clips;
    clips.reserve(request.clips.size());
    for (BuildClip& clip : request.clips) {
        clips.push_back(AsyncClip{std::move(clip.clip), clip.looping, clip.tags, {}, clip.addMirrored, clip.timeWarps});
    }
    BuildOptions options;
    options.quantization = QuantizationOf(request.quantization);
    options.index = IndexOf(request.index);
    std::optional<MirrorTable> mirror;
    if (!request.mirrorPairs.empty()) {
        mirror.emplace();
        mirror->axis = request.mirrorAxis == "z" ? MirrorAxis::Z : MirrorAxis::X;
        for (const auto& pair : request.mirrorPairs) {
            mirror->pairs.push_back(MirrorPair{pair.first, pair.second});
        }
        options.mirror = &*mirror;
    }
    // Capture the submitted order, independent of any selection/library edits while the job runs.
    std::vector<std::string> names;
    names.reserve(clips.size());
    for (const auto& input : clips) {
        std::string label = input.clip ? input.clip->Id() : "";
        // The document names built clips "<library label>@<numeric guid>".
        if (const auto at = label.rfind('@'); at != std::string::npos && at > 0 && at + 1 < label.size() &&
            label.find_first_not_of("0123456789", at + 1) == std::string::npos) label.resize(at);
        names.push_back(std::move(label));
    }
    const auto currentOutput = request.skipIfCurrent ? request.output : std::filesystem::path{};
    auto job = DatabaseBuildJob::StartBuild(std::move(request.schema), std::move(clips), options, std::move(mirror), currentOutput);
    if (!job) {
        return nullptr;
    }
    return std::make_shared<Build>(std::move(job), std::move(request.output), std::move(names));
}

void WaitForBuilds() {
    DatabaseBuildJob::WaitForAllJobs();
}

void MirrorPreviewPose(const std::span<PosedJoint> pose, const std::span<const ClipBone> bones,
                       const std::span<const std::pair<std::string, std::string>> pairs, const bool reflectX) noexcept {
    if (pose.size() != bones.size()) return;
    for (const auto& [leftName, rightName] : pairs) {
        std::size_t left = bones.size();
        std::size_t right = bones.size();
        for (std::size_t i = 0U; i < bones.size(); ++i) {
            if (bones[i].name == leftName) left = i;
            else if (bones[i].name == rightName) right = i;
        }
        if (left == bones.size() || right == bones.size()) continue;
        std::swap(pose[left].x, pose[right].x);
        std::swap(pose[left].y, pose[right].y);
        std::swap(pose[left].z, pose[right].z);
    }
    for (PosedJoint& joint : pose) {
        if (reflectX) joint.x = -joint.x;
        else joint.z = -joint.z;
    }
}

std::vector<PosedJoint> SamplePose(const PoseClip& clip, const double timeSeconds, const bool looping) {
    const std::vector<PoseDrive::PosedJoint> pose = SampleClipPose(clip, timeSeconds, looping);
    std::vector<PosedJoint> out;
    out.reserve(pose.size());
    for (const PoseDrive::PosedJoint& joint : pose) {
        out.push_back(PosedJoint{joint.x, joint.y, joint.z, joint.parent});
    }
    return out;
}

} // namespace AE::PoseDrive::Api
