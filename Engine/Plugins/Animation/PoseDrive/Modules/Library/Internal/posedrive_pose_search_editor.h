// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_api.h"
#include "posedrive_document.h"
#include "posedrive_live_trace.h"
#include "posedrive_trace_review.h"
#include "posedrive_movement_pane.h"

#include <chrono>
#include <deque>
#include <functional>
#include <filesystem>
#include <vector>
#include <memory>
#include <map>
#include <string>

namespace AE::PoseDrive {

class PoseDatabase;
struct PoseSearchMatch final {
    std::uint32_t row = 0U;
    std::string clipName;
    AssetId clip = 0U;
    double time = 0.0;
    double cost = 0.0;
    bool looping = false;
    bool mirrored = false;
    float speed = 1.0F;
};

class PoseSearchEditor final : public std::enable_shared_from_this<PoseSearchEditor> {
public:
    explicit PoseSearchEditor(std::string databasePath);
    ~PoseSearchEditor();
    [[nodiscard]] bool Start();
    [[nodiscard]] const std::string& Error() const noexcept { return m_error; }
    [[nodiscard]] bool Dirty() const noexcept { return m_document.IsDirty(); }
    [[nodiscard]] ae::Widget Body();
    [[nodiscard]] ae::Widget Toolbar();
    [[nodiscard]] std::vector<ae::MenuItem> Menus();
    void Frame();
    void Save();
    void RequestClose(std::function<void()> closed);
    void OnDirtyChanged(std::function<void(bool)> callback) { m_onDirty = std::move(callback); }

private:
    [[nodiscard]] ae::Widget BuildToolbar();
    [[nodiscard]] ae::Widget BuildClipList();
    [[nodiscard]] ae::Widget BuildPreview();
    [[nodiscard]] ae::Widget BuildTagInspector();
    [[nodiscard]] ae::Widget BuildLiveTrace();
    void ShowLiveTrace(bool show);
    void RefreshWorkspaceViewVisibility();
    void RefreshLiveTrace();
    void RefreshTracePaths(bool frameCamera = false);
    void StopLiveTrace();
    void RequestTraceCapture();
    void BeginTraceCapture(std::uint64_t sourceToken);
    void UpdateTraceReviewLayout(bool hasDecision, bool hasPose);
    void RefreshReplay();
    [[nodiscard]] ae::Widget BuildReplayInspector(const ae::Widget& overview);
    void ShowReplayInspectorPage(int page);
    void RefreshReplayInspector(bool refreshTables = false);
    void RefreshReplayTimeline();
    void SeekReplayTimeline(float fraction);
    void RememberReplayDecision(std::uint64_t ordinal, double seconds);
    void ShowReplayPanel(bool show);
    void SelectClip(int row);
    void PreviewSelection();
    void ShowAuthoringPage(int page);
    void PreviewMatch(int row);
    void FindSimilar();
    [[nodiscard]] std::shared_ptr<const PoseDatabase> BuiltDatabase(std::string& problem);
    void LoadPreview();
    void TickPreview();
    void Refresh();
    void RefreshTags();
    void Changed();
    void SetStatus(const std::string& text, bool error = false);

    ae::Widget m_pageTabs, m_browse, m_clipPages, m_movementPage;
    int m_authoringPage = 0, m_loadedAuthoringRow = -1;
    std::string m_path, m_error;
    PoseDatabaseDocument m_document;
    std::function<void(bool)> m_onDirty;
    bool m_shownDirty = false, m_closeAsked = false, m_playing = true, m_seeking = false;
    int m_selected = -1, m_shownSelected = -2;
    double m_time = 0.0;
    std::chrono::steady_clock::time_point m_lastTick{};
    bool m_ticked = false;
    std::uint64_t m_revision = 1U, m_shownRevision = 0U;
    std::shared_ptr<const PoseClip> m_previewClip;
    std::shared_ptr<const PoseDatabase> m_built;
    std::filesystem::file_time_type m_builtStamp{};
    std::vector<PoseSearchMatch> m_matches;
    AssetId m_previewGuid = 0U;
    bool m_previewLooping = false, m_previewMirrored = false;
    bool m_previewMirrorX = true;
    std::vector<std::pair<std::string, std::string>> m_previewMirrorPairs;
    std::string m_filterTag;
    ae::View m_view;
    ae::Widget m_trajectoryBox, m_bonesBox;
    std::shared_ptr<MovementPane> m_movement;
    ae::Table m_clips;
    ae::Widget m_tags, m_play, m_scrubber, m_clock, m_save, m_undo, m_redo, m_status, m_clipSummary;
    ae::Widget m_tagFilter, m_searchSummary;
    ae::Table m_matchTable;

    bool m_showLiveTrace = false;
    std::chrono::steady_clock::time_point m_nextTraceRefresh{};
    std::vector<LivePoseTraceSource> m_traceSources;
    std::uint64_t m_traceSource = 0U;
    std::uint64_t m_traceOrdinal = 0U;
    bool m_traceStartRejected = false;
    ae::Widget m_traceNavigation, m_traceReviewActions, m_traceReadouts, m_traceReplayHint, m_traceGuide;
    ae::Widget m_traceGuideScroll, m_traceReviewBar, m_traceStats;
    std::optional<TraceReviewLayout> m_traceReviewLayout;
    std::optional<LivePoseTraceSource> m_recordedSource;
    std::shared_ptr<LivePoseTraceCapture> m_traceCapture;
    LivePoseTraceCapture::View m_traceView;
    ae::Widget m_authoring, m_livePane, m_liveTraceWorkspace, m_liveToggle, m_traceSelector, m_traceToggle;
    ae::Widget m_traceStatus, m_traceSourceLabel, m_traceSequence, m_traceBack, m_traceForward, m_traceLatest;
    ae::Widget m_traceDecision, m_traceRoute, m_traceDatabase, m_tracePlaying;
    ae::Table m_traceRows, m_traceChannels;
    ae::View m_replayView;
    ae::Widget m_replayPanel, m_replayToggle, m_replaySlider, m_replayClock, m_replayBack, m_replayNext,
               m_replayFollow, m_replayStatus, m_replayPlay, m_replayPoseTrack, m_replayDecisionTrack,
               m_replayTrajectories, m_replayDetails, m_replayDetailsToggle, m_replaySource,
               m_replayMatchedClip, m_replayContinuingClip, m_replaySearchStats, m_replayStop,
               m_replayTrackName, m_replayTrackReadout;
    ae::Widget m_inspectorTabs, m_inspectorPages, m_inspectorScoreFrame, m_inspectorScoreSummary,
               m_inspectorScoreRow, m_inspectorScoreValue, m_inspectorChannelFrame, m_inspectorChannelGap,
               m_inspectorChannelName, m_inspectorChannelValues;
    ae::Table m_inspectorScores, m_inspectorChannels;
    int m_replayInspectorPage = 0, m_replayPage = 0;
    bool m_replayInspectorDirty = true;
    ae::Timeline m_replayTimeline;
    std::string m_selectedReplayTrack;
    std::map<std::string, std::pair<ClipGuid, std::string>> m_replayClipTracks;
    std::uint64_t m_timelineOldest = 0U, m_timelineNewest = 0U;
    AeViewportReplayInfo m_replayInfo{};
    std::uint64_t m_replayOrdinal = 0U;
    struct ReplayDecision final {
        std::uint64_t ordinal = 0U;
        double seconds = 0.0;
        std::shared_ptr<const PoseSearchTraceFrame> decision;
    };
    std::deque<ReplayDecision> m_replayDecisions;
    bool m_replayVisible = false, m_replaySettingSlider = false, m_replayUnavailable = false;
    bool m_replayPlaying = false;
    double m_replayPlaybackStart = 0.0;
    std::chrono::steady_clock::time_point m_replayPlaybackClock{};
    ae::View m_tracePathView;
    ae::Widget m_tracePathPanel, m_tracePathToggle, m_tracePathLegend, m_traceCostsHeading;
    bool m_traceShowPaths = false;
    float m_tracePathRadius = 0.0F;
};

[[nodiscard]] bool OpenPoseSearchInWindow(const std::string& databasePath);
void ShutdownPoseSearchEditor();

} // namespace AE::PoseDrive
