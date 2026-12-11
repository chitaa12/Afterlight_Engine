// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_pose_search_node.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>

namespace AE::PoseDrive {

/// A single explicitly armed capture. Stopping or disconnecting freezes its history for inspection.
class LivePoseTraceCapture final {
public:
    struct View final {
        std::optional<PoseSearchTraceFrame> frame;
        std::uint64_t oldest = 0U, newest = 0U, displayed = 0U;
        bool recording = false, connected = false;
    };

    [[nodiscard]] bool Recording() const noexcept { return m_recording.load(std::memory_order_acquire); }

    void Stop() {
        std::lock_guard lock(m_mutex);
        m_recording.store(false, std::memory_order_release);
    }

    void Disconnect() {
        std::lock_guard lock(m_mutex);
        m_connected = false;
        m_recording.store(false, std::memory_order_release);
    }

    void Record(const PoseSearchTraceFrame& frame) {
        std::lock_guard lock(m_mutex);
        if (!m_recording.load(std::memory_order_relaxed) ||
            (!m_frames.empty() && m_frames.back().inputFrame == frame.inputFrame)) {
            return;
        }
        m_frames.push_back(frame);
        if (m_frames.size() > kPoseSearchTraceCapacity) {
            m_frames.pop_front();
            ++m_dropped;
        }
    }

    /// Zero follows the newest decision; nonzero is a capture ordinal, not a database or graph row.
    [[nodiscard]] View Read(const std::uint64_t ordinal) const {
        std::lock_guard lock(m_mutex);
        View view;
        view.recording = m_recording.load(std::memory_order_relaxed);
        view.connected = m_connected;
        if (!m_frames.empty()) {
            view.oldest = m_dropped + 1U;
            view.newest = m_dropped + m_frames.size();
            view.displayed = ordinal == 0U ? view.newest : std::clamp(ordinal, view.oldest, view.newest);
            view.frame = m_frames[static_cast<std::size_t>(view.displayed - view.oldest)];
        }
        return view;
    }

private:
    mutable std::mutex m_mutex;
    std::atomic<bool> m_recording{true};
    bool m_connected = true;
    std::uint64_t m_dropped = 0U;
    std::deque<PoseSearchTraceFrame> m_frames;
};

struct LivePoseTraceSource final {
    std::uint64_t token = 0U;
    ae::LiveGraphOwner owner;
    bool operator==(const LivePoseTraceSource&) const = default;
};

/// The runtime's inactive path is one per-instance atomic read, not a registry lock.
class LivePoseTraceEndpoint final {
public:
    explicit LivePoseTraceEndpoint(LivePoseTraceSource source) : Source(source) {}
    const LivePoseTraceSource Source;

    [[nodiscard]] std::shared_ptr<LivePoseTraceCapture> Recording() {
        if (!m_maybeRecording.load(std::memory_order_acquire)) {
            return {};
        }
        std::lock_guard lock(m_mutex);
        auto capture = m_capture.lock();
        if (!capture || !capture->Recording()) {
            m_maybeRecording.store(false, std::memory_order_release);
            return {};
        }
        return capture;
    }

private:
    friend class LivePoseTraceRegistry;
    [[nodiscard]] std::shared_ptr<LivePoseTraceCapture> Start() {
        std::lock_guard lock(m_mutex);
        if (auto active = m_capture.lock(); active && active->Recording()) {
            return {};
        }
        auto capture = std::make_shared<LivePoseTraceCapture>();
        m_capture = capture;
        m_maybeRecording.store(true, std::memory_order_release);
        return capture;
    }

    void Disconnect() {
        std::lock_guard lock(m_mutex);
        if (auto active = m_capture.lock()) {
            active->Disconnect();
        }
        m_maybeRecording.store(false, std::memory_order_release);
    }

    std::mutex m_mutex;
    std::atomic<bool> m_maybeRecording{false};
    std::weak_ptr<LivePoseTraceCapture> m_capture;
};

class LivePoseTraceRegistry final {
public:
    [[nodiscard]] std::shared_ptr<LivePoseTraceEndpoint> Add(ae::LiveGraphOwner owner) {
        std::lock_guard lock(m_mutex);
        auto endpoint = std::make_shared<LivePoseTraceEndpoint>(LivePoseTraceSource{++m_next, owner});
        m_sources.emplace(endpoint->Source.token, endpoint);
        return endpoint;
    }

    void Remove(std::uint64_t token) {
        std::lock_guard lock(m_mutex);
        auto it = m_sources.find(token);
        if (it == m_sources.end()) {
            return;
        }
        it->second->Disconnect();
        m_sources.erase(it);
    }

    [[nodiscard]] std::vector<LivePoseTraceSource> Sources() const {
        std::lock_guard lock(m_mutex);
        std::vector<LivePoseTraceSource> sources;
        sources.reserve(m_sources.size());
        for (const auto& [token, endpoint] : m_sources) {
            sources.push_back(endpoint->Source);
        }
        return sources;
    }

    [[nodiscard]] std::shared_ptr<LivePoseTraceCapture> Start(std::uint64_t token) {
        std::lock_guard lock(m_mutex);
        auto it = m_sources.find(token);
        return it == m_sources.end() ? nullptr : it->second->Start();
    }

private:
    mutable std::mutex m_mutex;
    std::uint64_t m_next = 0U;
    std::map<std::uint64_t, std::shared_ptr<LivePoseTraceEndpoint>> m_sources;
};

[[nodiscard]] inline const std::shared_ptr<LivePoseTraceRegistry>& LivePoseTraces() {
    static const auto registry = std::make_shared<LivePoseTraceRegistry>();
    return registry;
}

/// Owned only by the graph instance. Preview and old host steps cannot register a source.
class LivePoseTraceBinding final {
public:
    explicit LivePoseTraceBinding(std::shared_ptr<LivePoseTraceRegistry> registry = {}) : m_registry(std::move(registry)) {}
    ~LivePoseTraceBinding() { Reset(); }
    LivePoseTraceBinding(const LivePoseTraceBinding&) = delete;
    LivePoseTraceBinding& operator=(const LivePoseTraceBinding&) = delete;

    void BeforeStep(std::optional<ae::LiveGraphOwner> owner, PoseSearchNode& node) {
        if (m_source && (!owner || m_source->Source.owner != *owner)) {
            Reset();
        }
        if (owner && !m_source) {
            if (!m_registry) {
                m_registry = LivePoseTraces();
            }
            m_source = m_registry->Add(*owner);
        }
        auto capture = m_source ? m_source->Recording() : nullptr;
        if (capture != m_capture.lock()) {
            node.SetTraceCapture(false);
            if (capture) {
                node.SetTraceCapture(true);
            }
            m_capture = capture;
        } else if (m_wasRecording && !capture) {
            node.SetTraceCapture(false); // The window may have released the last reference.
        }
        m_wasRecording = static_cast<bool>(capture);
    }

    void AfterStep(const PoseSearchNode& node) const {
        if (m_wasRecording) {
            if (auto capture = m_capture.lock()) {
                if (const auto* frame = node.LastTraceFrame()) {
                    capture->Record(*frame);
                }
            }
        }
    }

private:
    void Reset() {
        if (m_source) {
            m_registry->Remove(m_source->Source.token);
            m_source.reset();
        }
    }
    std::shared_ptr<LivePoseTraceRegistry> m_registry;
    std::shared_ptr<LivePoseTraceEndpoint> m_source;
    std::weak_ptr<LivePoseTraceCapture> m_capture;
    bool m_wasRecording = false;
};

} // namespace AE::PoseDrive
