// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_clip.h"
#include "posedrive_takedown_document.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace AE::PoseDrive {

/// The legacy Interaction editor, built out of the engine's widgets (ae.ui.v1) and shown by a window of its own.
///
///   [ Save | Undo Redo | + Row ]
///   [ the rows: id, where the pair stands, tolerance, when it fits, the two clips, what each does at the end ]
///   [ test: where the two characters stand, and which rows fit | problems, checked against an animation library ]
///   [ status ]
///
/// A click on a cell opens a menu or a dialog for it. The document (`TakedownDocument`) holds every edit; this class
/// shows it and sends edits to it. Every callback it gives a widget holds a weak reference to the editor, so a widget
/// outliving the editor answers nothing.
class LegacyInteractionEditor final : public std::enable_shared_from_this<LegacyInteractionEditor> {
public:
    explicit LegacyInteractionEditor(std::string path);
    ~LegacyInteractionEditor();
    LegacyInteractionEditor(const LegacyInteractionEditor&) = delete;
    LegacyInteractionEditor& operator=(const LegacyInteractionEditor&) = delete;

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

    [[nodiscard]] ae::Widget Body(bool toolbar = false);
    [[nodiscard]] ae::Widget Toolbar();
    [[nodiscard]] std::vector<ae::MenuItem> Menus();

    /// Once a frame while shown: brings the widgets up to date with the document.
    void Frame();
    void Save();
    /// Closes now when there is nothing to lose, else asks. `onClosed` is called once the editor may go.
    void RequestClose(std::function<void()> onClosed);
    void OnDirtyChanged(std::function<void(bool dirty)> handler) {
        m_onDirty = std::move(handler);
    }

private:
    [[nodiscard]] ae::Widget BuildToolbar();
    [[nodiscard]] ae::Widget BuildRowsPane();
    [[nodiscard]] ae::Widget BuildTestPane();
    [[nodiscard]] ae::Widget BuildProblemsPane();
    [[nodiscard]] ae::Widget BuildPreviewPane();

    void Refresh();
    void RebuildNumbersStrip();
    void RunTest();
    /// The victim's pose from the three numbers the sliders hold, relative to the attacker.
    void PlaceVictim();
    /// Once a frame: the clips of the selected row, the clock, and what the view draws.
    void TickPreview();
    void LoadPreviewClips();
    /// The two clip dropdowns: the library's clips, with the selected row's clip chosen.
    void SyncClipCombos(const TakedownRow& row);
    [[nodiscard]] std::vector<AeViewBone> PreviewBones(const TakedownRow& row);
    [[nodiscard]] int SelectedRow() const;
    void SetStatus(const std::string& text, bool problem = false);
    void Changed() {
        ++m_revision;
    }
    /// What an edit of the document answered: a refusal goes to the status line, an accepted edit shows.
    void Report(const std::string& refusal);

    [[nodiscard]] std::string CellText(int row, int column) const;
    void CellClicked(int row, int column, float x, float y);
    void ShowRowMenu(int row, float x, float y);
    void ShowAnchorMenu(int row, float x, float y);
    void ShowConditionsMenu(int row, float x, float y);
    void ShowClipMenu(int row, TakedownWho who, float x, float y);
    void ShowHandoffMenu(int row, HandoffSlot slot, float x, float y);

    void AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
                 std::function<void(const std::string&)> onAccepted);
    void AddRowDialog(int after);
    void ToleranceDialog(int row);
    /// `condition` of `row`, or a new one when `condition` is -1.
    void ConditionDialog(int row, int condition);
    void HandoffDialog(int row, HandoffSlot slot, TakedownWho who);
    void AnchorsDialog(int row);

    /// The animation libraries of the project (by path from the content root).
    [[nodiscard]] std::vector<std::string> ProjectLibraries() const;
    /// The clip names of the animation library chosen to check against (empty when none).
    [[nodiscard]] std::vector<std::string> LibraryClips() const;
    /// Every number a start condition reads that is not about the partner, once each, in the order they first appear.
    [[nodiscard]] std::vector<std::string> GraphNumbersRead() const;

    std::string m_path;
    TakedownDocument m_document;
    std::string m_error;
    std::function<void()> m_onClosed;
    std::function<void(bool)> m_onDirty;
    bool m_closeAsked = false;
    bool m_shownDirty = false;

    std::uint64_t m_revision = 1U;
    std::uint64_t m_shownRevision = 0U;
    /// What the graph-number fields were built from; a change rebuilds them.
    std::string m_structure;
    bool m_testStale = true;

    // Where the two characters stand for the test (x to the right, z ahead, yaw in radians).
    PlanarPose m_attacker;
    PlanarPose m_victim;
    std::map<std::string, double> m_graphNumbers;
    TakedownTestResult m_test;
    std::vector<TakedownProblem> m_problemList;
    std::vector<std::string> m_libraries;
    // The preview: the selected row's two clips, played together where the row would start them.
    ae::View m_view;
    std::shared_ptr<const PoseClip> m_previewClips[2];
    std::string m_previewKey;
    // Frames since the clips were loaded: the view frames the pair a moment after it is made, once it has a size.
    int m_previewTicks = 0;
    bool m_playing = true;
    bool m_seeking = false;
    double m_time = 0.0;
    bool m_ticked = false;
    std::chrono::steady_clock::time_point m_lastTick;
    // Where the victim stands relative to the attacker: how far, which way (radians from the attacker's facing), and
    // which way the victim faces.
    float m_distance = 1.0F;
    float m_bearing = 0.0F;
    float m_facing = 3.14159265F;
    ae::Widget m_playButton;
    ae::Widget m_scrubber;
    ae::Widget m_clock;
    ae::Widget m_previewNote;
    ae::Widget m_distanceLabel;
    ae::Widget m_bearingLabel;
    ae::Widget m_facingLabel;
    std::string m_checkAgainst;

    ae::Widget m_saveButton;
    ae::Widget m_undoButton;
    ae::Widget m_redoButton;
    ae::Table m_rows;
    ae::Widget m_numberRows;
    ae::Widget m_testResult;
    ae::Table m_problems;
    ae::Widget m_problemSummary;
    ae::Widget m_libraryCombo;
    ae::Widget m_clipCombos[2];
    ae::Widget m_status;
};

} // namespace AE::PoseDrive
