// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_async_build.h"
#include "posedrive_build_key.h"

#include <exception>
#include <new>
#include <string_view>
#include <thread>
#include <utility>

namespace AE::PoseDrive {

namespace {

[[nodiscard]] std::vector<BuildClip> ViewOf(const std::vector<AsyncClip>& clips) {
    std::vector<BuildClip> view;
    view.reserve(clips.size());
    for (const AsyncClip& entry : clips) {
        view.push_back(BuildClip{entry.clip.get(), entry.looping, entry.tags, entry.ranges, entry.addMirrored, entry.timeWarps});
    }
    return view;
}

std::mutex g_jobsMutex;
std::mutex g_waitMutex;
struct Worker final {
    explicit Worker(std::shared_ptr<std::atomic<bool>> finished) : done(std::move(finished)) {}
    Worker(Worker&&) noexcept = default;
    Worker& operator=(Worker&&) noexcept = default;
    ~Worker() { if (thread.joinable()) thread.join(); }
    std::shared_ptr<std::atomic<bool>> done;
    std::thread thread;
};
std::vector<Worker> g_workers;

[[nodiscard]] BuildResult Stopped(const BuildCode code, const std::string_view message) noexcept {
    BuildResult result;
    result.code = code;
    // Even a failed message allocation must leave a terminal job state.
    try { result.message = message; } catch (...) {}
    return result;
}

[[nodiscard]] BuildResult CancelledResult() noexcept {
    return Stopped(BuildCode::Cancelled, "The build was cancelled.");
}

} // namespace

std::shared_ptr<DatabaseBuildJob> DatabaseBuildJob::StartBuild(PoseSchema schema,
                                                               std::vector<AsyncClip> clips, BuildOptions options,
                                                               std::optional<MirrorTable> mirror,
                                                               std::filesystem::path currentOutput) {
    std::shared_ptr<DatabaseBuildJob> job(new DatabaseBuildJob());
    job->m_schema = std::move(schema);
    job->m_currentOutput = std::move(currentOutput);
    if (mirror) {
        job->m_mirror = std::move(*mirror);
        options.mirror = &job->m_mirror;
    }
    job->m_clips = std::move(clips);
    job->m_options = std::move(options);
    job->m_options.control = &job->m_control;
    Launch(job);
    return job;
}

std::shared_ptr<DatabaseBuildJob> DatabaseBuildJob::StartUpdate(
                                                                std::shared_ptr<const PoseDatabase> existing,
                                                                std::vector<AsyncClip> addClips,
                                                                std::vector<std::string> removeClips,
                                                                BuildOptions options) {
    std::shared_ptr<DatabaseBuildJob> job(new DatabaseBuildJob());
    job->m_existing = std::move(existing);
    job->m_clips = std::move(addClips);
    job->m_remove = std::move(removeClips);
    job->m_options = std::move(options);
    job->m_options.control = &job->m_control;
    job->m_isUpdate = true;
    Launch(job);
    return job;
}

void DatabaseBuildJob::Launch(const std::shared_ptr<DatabaseBuildJob>& job) {
    try {
        std::lock_guard lock(g_jobsMutex);
        for (auto it = g_workers.begin(); it != g_workers.end();) {
            if (it->done->load(std::memory_order_acquire)) {
                it->thread.join();
                it = g_workers.erase(it);
            } else {
                ++it;
            }
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        // Allocate the registry entry before starting; a failed thread start must not leave
        // a phantom job behind. The registry, not the window, owns the joinable thread.
        g_workers.emplace_back(done);
        try {
            g_workers.back().thread = std::thread([job, done] {
                job->Run();
                done->store(true, std::memory_order_release);
            });
        } catch (...) {
            g_workers.pop_back();
            throw;
        }
    } catch (...) {
        job->Finish(Stopped(BuildCode::NativeFailure, "The database build worker could not start."), {});
    }
}

void DatabaseBuildJob::WaitForAllJobs() {
    std::lock_guard waiting(g_waitMutex);
    for (;;) {
        std::vector<Worker> workers;
        {
            std::lock_guard lock(g_jobsMutex);
            if (g_workers.empty()) return;
            workers.swap(g_workers);
        }
        // Join actual thread exit, including destruction of captured clip/job handles.
        // Do not hold the registry lock across a worker's last asset callback.
        for (Worker& worker : workers) worker.thread.join();
    }
}

void DatabaseBuildJob::Run() {
    {
        std::lock_guard lock(m_mutex);
        m_state = JobState::Running;
    }
    BuildResult result;
    PoseDatabase database;
    bool upToDate = false;
    try {
        if (m_control.cancel.load(std::memory_order_relaxed)) {
            Finish(CancelledResult(), {});
            return;
        }
        const std::vector<BuildClip> view = ViewOf(m_clips);
        if (m_isUpdate) {
            if (m_existing == nullptr) {
                result.code = BuildCode::NotLoaded;
                result.message = "There is no database to update.";
            } else {
                result = UpdatePoseDatabase(*m_existing, view, m_remove, m_options, database);
            }
        } else {
            if (!m_currentOutput.empty()) {
                PoseDatabase existing;
                if (PoseDatabase::Load(m_currentOutput, existing).IsOk() && existing.BuildKey() != 0U) {
                    const BuildKeyResult key = ComputeBuildKey(m_schema, m_options, view);
                    if (key.ok && key.key == existing.BuildKey()) {
                        result.code = BuildCode::Ok;
                        database = std::move(existing);
                        upToDate = true;
                    }
                }
            }
            if (!upToDate && !m_control.cancel.load(std::memory_order_relaxed)) {
                result = BuildPoseDatabase(m_schema, view, m_options, database);
            }
        }
        if (m_control.cancel.load(std::memory_order_relaxed)) {
            Finish(CancelledResult(), {});
            return;
        }
    } catch (const std::bad_alloc&) {
        result = Stopped(BuildCode::NativeFailure, "There is not enough memory to build the database.");
    } catch (const std::exception& error) {
        result = Stopped(BuildCode::NativeFailure, error.what());
    } catch (...) {
        result = Stopped(BuildCode::NativeFailure, "The database build stopped unexpectedly.");
    }
    if (!result.IsOk()) database = {};
    Finish(std::move(result), std::move(database), upToDate);
}

void DatabaseBuildJob::Finish(BuildResult result, PoseDatabase database, const bool upToDate) {
    std::lock_guard lock(m_mutex);
    m_state = result.IsOk() ? JobState::Succeeded
                            : (result.code == BuildCode::Cancelled ? JobState::Cancelled : JobState::Failed);
    m_result = std::move(result);
    m_database = std::move(database);
    m_upToDate = m_result.IsOk() && upToDate;
    // The inputs are not needed any more; let go of the clips and the old database.
    m_clips.clear();
    m_existing.reset();
    m_finished.notify_all();
}

JobProgress DatabaseBuildJob::Progress() const {
    JobProgress progress;
    {
        std::lock_guard lock(m_mutex);
        progress.state = m_state;
    }
    progress.clipsDone = m_control.clipsDone.load(std::memory_order_relaxed);
    progress.clipsTotal = m_control.clipsTotal.load(std::memory_order_relaxed);
    return progress;
}

bool DatabaseBuildJob::IsFinished() const {
    std::lock_guard lock(m_mutex);
    return m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
}

void DatabaseBuildJob::Cancel() noexcept {
    m_control.cancel.store(true, std::memory_order_relaxed);
}

void DatabaseBuildJob::Wait() {
    std::unique_lock lock(m_mutex);
    m_finished.wait(lock, [this] {
        return m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
    });
}

bool DatabaseBuildJob::Take(BuildResult& outResult, PoseDatabase& outDatabase, bool* upToDate) {
    std::lock_guard lock(m_mutex);
    const bool finished = m_state == JobState::Succeeded || m_state == JobState::Failed || m_state == JobState::Cancelled;
    if (!finished || m_taken) {
        return false;
    }
    m_taken = true;
    if (upToDate != nullptr) *upToDate = m_upToDate;
    outResult = std::move(m_result);
    outDatabase = std::move(m_database);
    return true;
}

} // namespace AE::PoseDrive
