// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_api.h"
#include "posedrive_clip_checks.h"
#include "posedrive_database.h"
#include "posedrive_document.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace AE::PoseDrive {

/// The Pose Database editor, built out of the engine's widgets (ae.ui.v1) and shown by whoever hosts it: a window of
/// its own, or a tab of an Entity Editor.
///
///   [ Save | Undo Redo | Build / Cancel  progress ]
///   [ animation library + clips | preview + transport ]
///   [ schema details + build    | channels / statistics ]
///   [ status ]
///
/// The document (`PoseDatabaseDocument`) holds every edit; this class shows it and sends edits to it. Every callback
/// it gives the editor holds a weak reference to it, so a widget outliving the editor answers nothing.
class DatabaseEditor final : public std::enable_shared_from_this<DatabaseEditor> {
public:
    explicit DatabaseEditor(std::string path);
    ~DatabaseEditor();
    DatabaseEditor(const DatabaseEditor&) = delete;
    DatabaseEditor& operator=(const DatabaseEditor&) = delete;

    /// Opens the file. False (with `Error()`) when it cannot be read.
    [[nodiscard]] bool Start();
    [[nodiscard]] const std::string& Error() const noexcept {
        return m_error;
    }
    [[nodiscard]] const std::string& Path() const noexcept {
        return m_path;
    }
    [[nodiscard]] bool Dirty() const noexcept {
        return m_document.IsDirty();
    }
    [[nodiscard]] bool IsBuilding() const noexcept;

    /// The widgets, made once. With `toolbar` the toolbar row is the first thing of the body (a tab has no header to
    /// put it in); otherwise `Toolbar()` is for the window to place.
    [[nodiscard]] ae::Widget Body(bool toolbar);
    [[nodiscard]] ae::Widget Toolbar();
    [[nodiscard]] std::vector<ae::MenuItem> Menus();

    /// Once a frame while shown: follows a build, plays the preview, brings the widgets up to date with the document.
    void Frame();
    void Save();
    /// Closes now when there is nothing to lose, else asks. `onClosed` is called once the editor may go.
    void RequestClose(std::function<void()> onClosed);
    /// Called when the document turns dirty or clean.
    void OnDirtyChanged(std::function<void(bool dirty)> handler) {
        m_onDirty = std::move(handler);
    }

private:
    struct Job final {
        std::shared_ptr<Api::IBuild> build;
    };

    [[nodiscard]] ae::Widget BuildToolbar();
    [[nodiscard]] ae::Widget BuildLeft();
    [[nodiscard]] ae::Widget BuildRight();
    [[nodiscard]] ae::Widget BuildCenter();
    [[nodiscard]] ae::Widget BuildAnalysisPane();
    [[nodiscard]] ae::Widget BuildChannelsPane();
    [[nodiscard]] ae::Widget BuildStatisticsPane();
    [[nodiscard]] ae::Widget BuildSearchPane();
    void ShowWorkspacePage(int page);
    [[nodiscard]] ae::Widget Field(const std::string& placeholder, std::function<bool(const std::string&)> apply);

    void Refresh();
    void RefreshClips();
    void RefreshStatistics();
    void SetStatus(const std::string& text, bool problem = false);
    void Changed() {
        ++m_revision;
    }

    /// `force` builds even when the file on disk was made from exactly the same inputs.
    void StartBuild(bool force = false);
    void CancelBuild();
    void FollowBuild();
    void ShowLibraryMenu();
    void ShowClipMenu(float x, float y, bool anchored = false);
    void RefreshSelection();
    void RecreateClipTable();
    void ToggleSelected(bool loop);
    void EditTags(std::vector<std::size_t> clips);
    void EditSpeeds(std::vector<std::size_t> clips);
    void EditRequirements(std::vector<std::size_t> clips);
    void ToggleMirror(const std::vector<std::size_t>& clips);
    void CommitMirror(const std::string& axis, const std::string& pairsText);
    void EditChannel(int index);
    void RemoveChannel(int index);
    void DuplicateChannel(int index);
    [[nodiscard]] std::vector<std::size_t> SelectedClips() const;

    void TickPreview();
    void LoadPreviewClip();
    [[nodiscard]] std::vector<AeViewBone> PreviewBones() const;
    /// The root's path at the offsets of the schema's trajectory channels around the previewed pose: what the search reads.
    [[nodiscard]] std::vector<AeViewLine> PreviewLines() const;
    /// `clip` posed at `time` as view bones, standing at `offsetX` with its root's ground position taken out. `look`:
    /// 0 the preview (joints the schema reads in the accent colour), 1 a ghost, 2 the picked ghost.
    [[nodiscard]] std::vector<AeViewBone> PoseBones(const PoseClip& clip, double time, bool looping, float offsetX, int look) const;
    void ShowBottomTab(int tab);

    /// One pose the built database found for the query: where it is, and how far it is.
    struct Match final {
        std::uint32_t row = 0U;
        std::string clipName;
        AssetId clip = 0U;
        bool looping = false;
        double time = 0.0;
        float cost = 0.0F;
    };
    void FindSimilar();
    [[nodiscard]] std::shared_ptr<const PoseDatabase> BuiltDatabase(std::string& problem);
    [[nodiscard]] std::shared_ptr<const PoseClip> ClipOfAsset(AssetId clip);
    [[nodiscard]] std::vector<AeViewBone> GhostBones() const;

    std::string m_path;
    PoseDatabaseDocument m_document;
    std::string m_error;
    std::function<void()> m_onClosed;
    std::function<void(bool)> m_onDirty;
    bool m_closeAsked = false;
    bool m_shownDirty = false;

    std::uint64_t m_revision = 1U;
    std::uint64_t m_shownRevision = 0U;
    std::string m_filter;
    std::string m_shownFilter;
    std::vector<int> m_visible;
    std::vector<AssetId> m_visibleIds;
    ClipChecks m_clipChecks;

    // The preview: the picked clip's skeleton, played in a view of its own.
    ae::View m_view;
    std::shared_ptr<const PoseClip> m_previewClip;
    AssetId m_previewGuid = 0U;
    bool m_previewLooping = false;
    bool m_playing = true;
    bool m_seeking = false;
    double m_time = 0.0;
    std::chrono::steady_clock::time_point m_lastTick{};
    bool m_ticked = false;

    Job m_job;

    ae::Widget m_saveButton;
    ae::Widget m_undoButton;
    ae::Widget m_redoButton;
    ae::Widget m_buildButton;
    ae::Widget m_progress;
    ae::Widget m_progressText;
    ae::Widget m_libraryButton;
    ae::Widget m_clipTableHost;
    ae::Widget m_clipSummary, m_clipActions, m_editTags, m_selectionLabel, m_selectAll;
    ae::Widget m_workspaceTabs, m_workspacePages;
    int m_workspacePage = 0;
    ae::Table m_clips;
    ae::Widget m_playButton;
    ae::Widget m_scrubber;
    ae::Widget m_clock;
    ae::Widget m_trajectoryBox, m_bonesBox;
    ae::Widget m_idField;
    ae::Widget m_rateField;
    ae::Widget m_rootField;
    ae::Widget m_forwardField;
    ae::Widget m_tagsField;
    ae::Widget m_mirrorAxis;
    ae::Widget m_mirrorPairs;
    ae::Widget m_quantization;
    ae::Widget m_index;
    ae::Table m_channels;
    ae::Widget m_problem;
    ae::Widget m_status;
    ae::Widget m_buildSummary;
    // The Search tab: the poses of the built database most like the one being previewed, drawn as ghosts.
    ae::Table m_matchTable;
    ae::Widget m_searchSummary;
    std::vector<Match> m_matches;
    std::shared_ptr<const PoseDatabase> m_built;
    std::filesystem::file_time_type m_builtStamp{};
    std::map<AssetId, std::shared_ptr<const PoseClip>> m_ghostClips;
    ae::Widget m_bottomTabs;
    ae::Widget m_bottomStack;
    std::vector<ae::Widget> m_statRows;
};

} // namespace AE::PoseDrive
