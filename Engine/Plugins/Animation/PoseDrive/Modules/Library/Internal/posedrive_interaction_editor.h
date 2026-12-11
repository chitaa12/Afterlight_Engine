// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_clip.h"
#include "posedrive_interaction_document.h"
#include "posedrive_interaction_test_setup.h"

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace AE::PoseDrive {

/// The Interaction editor, built out of the engine's widgets (ae.ui.v1) and shown by a window of its own.
///
///   [ Save | Undo Redo ]
///   [ viewport and transport | Details: Test / Clips ]
///   [ optional dock: Roles / Rules / Problems ]
///
/// A click on a cell opens a menu or a dialog for it. The document (`InteractionDocument`) holds every edit; this class
/// shows it and sends edits to it. Every callback it gives a widget holds a weak reference to the editor, so a widget
/// outliving the editor answers nothing.
class InteractionEditor final : public std::enable_shared_from_this<InteractionEditor> {
public:
    explicit InteractionEditor(std::string path);
    ~InteractionEditor();
    InteractionEditor(const InteractionEditor&) = delete;
    InteractionEditor& operator=(const InteractionEditor&) = delete;

    /// Opens the file. False (with `Error()`) when it cannot be read.
    [[nodiscard]] bool Start();
    [[nodiscard]] const std::string& Error() const noexcept {
        return m_error;
    }
    [[nodiscard]] const std::string& Path() const noexcept {
        return m_path;
    }
    [[nodiscard]] bool Dirty() const noexcept {
        return m_document.IsDirty() || m_testSetup != m_savedTestSetup || HasInvalidTestInput();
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
    static constexpr std::size_t kMaximumPreviewRoles = 8U;

    [[nodiscard]] ae::Widget BuildToolbar();
    [[nodiscard]] ae::Widget BuildRolesPane();
    [[nodiscard]] ae::Widget BuildRulesPane();
    [[nodiscard]] ae::Widget BuildPreviewPane();
    [[nodiscard]] ae::Widget BuildClipsPane();
    [[nodiscard]] ae::Widget BuildDetailsPane();
    [[nodiscard]] ae::Widget BuildTestPane();
    [[nodiscard]] ae::Widget BuildProblemsPane();

    void Refresh();
    void RebuildNumbersStrip();
    void RebuildClipRows();
    void RunTest();
    void SetStatus(const std::string& text, bool problem = false);
    void Changed() {
        ++m_revision;
    }
    /// What an edit of the document answered: a refusal goes to the status line, an accepted edit shows.
    void Report(const std::string& refusal);
    /// The partner's pose from the three numbers the sliders hold, relative to the leader.
    void PlacePartner();
    [[nodiscard]] bool HasInvalidTestInput() const noexcept;
    void TickPreview();
    void FramePreview();
    void LoadPreviewClips();
    [[nodiscard]] std::vector<AeViewBone> PreviewBones();

    [[nodiscard]] std::string RoleCell(int row, int column) const;
    [[nodiscard]] std::string ConditionCell(int row, int column) const;
    [[nodiscard]] std::string LinkCell(int row, int column) const;
    void RoleClicked(int row, int column, float x, float y);
    void ShowRoleMenu(int row, float x, float y);
    void ShowClipMenu(int row, float x, float y);
    void ShowContactsMenu(int row, float x, float y);
    void ShowConditionMenu(int row, float x, float y);
    void ShowLinkMenu(int row, float x, float y);
    void ShowTestResult();

    void AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
                 std::function<void(const std::string&)> onAccepted);
    void AnchorDialog(int role);
    void ContactDialog(int role, int contact);
    void LinkDialog(int link);
    void ConditionDialog(int condition);
    void CorrectionDialog();
    void AddDirectedVariantDialog();
    void DirectedSetupDialog();
    void ShowDirectedExitsMenu();
    void DirectedExitDialog(DirectedExitPhase phase, DirectedParticipant participant);

    [[nodiscard]] std::vector<std::string> ProjectLibraries() const;
    /// The clip names of the animation library chosen (empty when none).
    [[nodiscard]] std::vector<std::string> LibraryClips() const;
    /// Every number a start condition reads that is not about the partner, once each, in the order they first appear.
    [[nodiscard]] std::vector<std::string> GraphNumbersRead() const;

    std::string m_path;
    InteractionDocument m_document;
    std::string m_error;
    std::function<void()> m_onClosed;
    std::function<void(bool)> m_onDirty;
    bool m_closeAsked = false;
    bool m_shownDirty = false;

    std::uint64_t m_revision = 1U;
    std::uint64_t m_shownRevision = 0U;
    std::string m_structure;
    std::string m_roleKey;
    bool m_testStale = true;

    // Where the two characters stand for the test (x to the right, z ahead, yaw in radians): the leader by numbers, the
    // partner by how far, which way (radians from the leader's facing) and which way it faces.
    std::filesystem::path m_testSetupPath;
    InteractionTestSetup m_testSetup;
    InteractionTestSetup m_savedTestSetup;
    PlanarPose m_partner;
    std::array<bool, 3> m_invalidLeaderFields{};
    std::set<std::string> m_invalidGraphNumbers;
    InteractionTestResult m_test;
    std::vector<InteractionProblem> m_problemList;
    std::vector<std::string> m_libraries;
    std::string m_checkAgainst;

    // The preview: every role's clip, played together where the set puts them.
    ae::View m_view;
    std::shared_ptr<const PoseClip> m_previewClips[kMaximumPreviewRoles];
    std::string m_previewKey;
    int m_previewTicks = 0;
    bool m_previewMatched = false;
    bool m_playing = true;
    bool m_seeking = false;
    double m_time = 0.0;
    bool m_ticked = false;
    std::chrono::steady_clock::time_point m_lastTick;

    ae::Widget m_saveButton;
    ae::Widget m_undoButton;
    ae::Widget m_redoButton;
    ae::Table m_roles;
    ae::Table m_conditions;
    ae::Table m_links;
    ae::Widget m_conditionsHint;
    ae::Widget m_linksHint;
    ae::Widget m_correctionLabel;
    ae::Widget m_directedSetupButton;
    ae::Widget m_directedExitsButton;
    ae::Widget m_numberRows;
    ae::Widget m_clipRows;
    std::vector<ae::Widget> m_clipCombos;
    ae::Widget m_variantCombo;
    ae::Widget m_variantLabel;
    ae::Widget m_addDirectedVariantButton;
    std::vector<std::string> m_variantNames;
    bool m_syncingVariants = false;
    ae::Widget m_libraryCombo;
    ae::Widget m_testResult;
    ae::Widget m_testState;
    ae::Table m_problems;
    ae::Widget m_problemSummary;
    ae::Widget m_playButton;
    ae::Widget m_scrubber;
    ae::Widget m_clock;
    ae::Widget m_previewNote;
    ae::Widget m_detailsPane;
    ae::Widget m_authoringDock;
    ae::Widget m_distanceLabel;
    ae::Widget m_bearingLabel;
    ae::Widget m_facingLabel;
    ae::Widget m_status;
};

} // namespace AE::PoseDrive
