// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "posedrive_database_builder.h"
#include "posedrive_mirror_table.h"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace AE::PoseDrive {

// Builds and updates pose databases on a thread of their own, so a large cook does not stall the caller. One job
// runs on one thread (the build itself is single threaded). The job owns what it
// reads: clips are shared, the schema and options are copied, so the caller may drop its own references at once.

/// A clip handed to a job. Shared so it stays alive for as long as the job needs it.
struct AsyncClip final {
    std::shared_ptr<const PoseClip> clip;
    bool looping = false;
    std::uint32_t tags = 0U;
    std::vector<TagRange> ranges;
    bool addMirrored = false;
    std::vector<float> timeWarps;
};

enum class JobState : std::uint8_t {
    /// Queued, not yet picked up by a worker.
    Pending = 0,
    Running,
    /// Finished and produced a database (see `DatabaseBuildJob::Take`).
    Succeeded,
    /// Finished with an error (the result says which).
    Failed,
    /// Stopped by `Cancel()` before it produced anything.
    Cancelled,
};

struct JobProgress final {
    JobState state = JobState::Pending;
    std::uint32_t clipsDone = 0U;
    std::uint32_t clipsTotal = 0U;
};

class DatabaseBuildJob final : public std::enable_shared_from_this<DatabaseBuildJob> {
public:
    DatabaseBuildJob(const DatabaseBuildJob&) = delete;
    DatabaseBuildJob& operator=(const DatabaseBuildJob&) = delete;

    /// Queues a full build of `clips` under `schema`.
    [[nodiscard]] static std::shared_ptr<DatabaseBuildJob> StartBuild(PoseSchema schema,
                                                                       std::vector<AsyncClip> clips,
                                                                       BuildOptions options,
                                                                       std::optional<MirrorTable> mirror = std::nullopt,
                                                                       std::filesystem::path currentOutput = {});
    /// Queues an update of `existing` (see `UpdatePoseDatabase`); the job keeps `existing` alive.
    [[nodiscard]] static std::shared_ptr<DatabaseBuildJob> StartUpdate(
                                                                        std::shared_ptr<const PoseDatabase> existing,
                                                                        std::vector<AsyncClip> addClips,
                                                                        std::vector<std::string> removeClips,
                                                                        BuildOptions options);

    [[nodiscard]] JobProgress Progress() const;
    [[nodiscard]] bool IsFinished() const;
    /// Asks the job to stop. A job still queued never starts; a running one stops after the step it is in.
    void Cancel() noexcept;
    /// Blocks until the job has finished.
    void Wait();
    /// Once finished: moves the database and the result out. False while the job is still running, or when they
    /// were taken already. A failed or cancelled job gives its result and an unloaded database.
    [[nodiscard]] bool Take(BuildResult& outResult, PoseDatabase& outDatabase, bool* upToDate = nullptr);

    /// Blocks until no job is running any more. A plugin calls this before it unloads: a job's thread runs the plugin's
    /// code.
    static void WaitForAllJobs();

private:
    DatabaseBuildJob() = default;
    static void Launch(const std::shared_ptr<DatabaseBuildJob>& job);
    void Run();
    void Finish(BuildResult result, PoseDatabase database, bool upToDate = false);

    mutable std::mutex m_mutex;
    std::condition_variable m_finished;
    JobState m_state = JobState::Pending;
    BuildResult m_result;
    PoseDatabase m_database;
    bool m_taken = false;
    bool m_upToDate = false;

    BuildControl m_control;
    BuildOptions m_options;
    MirrorTable m_mirror;
    PoseSchema m_schema;
    std::vector<AsyncClip> m_clips;
    std::shared_ptr<const PoseDatabase> m_existing;
    std::vector<std::string> m_remove;
    std::filesystem::path m_currentOutput;
    bool m_isUpdate = false;
};

} // namespace AE::PoseDrive
