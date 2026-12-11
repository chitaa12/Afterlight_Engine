// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include "ae_plugin.hpp"
#include "posedrive_router_document.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace AE::PoseDrive {

/// The Pose Router editor, built out of the engine's widgets (ae.ui.v1) and shown by a window of its own.
///
///   [ Save | Undo Redo | + Row  Fill...  + Input ]
///   [ the routes: one row per route, one column per input, the result, and what the test says | the inputs ]
///   [ test: a value per input, and which row wins    | problems: rows never reached, combinations nothing accepts ]
///   [ status ]
///
/// A click on a cell opens a menu for it (any, is, is not, one of, none of, a range). The document
/// (`RouterDocument`) holds every edit; this class shows it and sends edits to it. Every callback it gives the editor
/// holds a weak reference to it, so a widget outliving the editor answers nothing.
class RouterEditor final : public std::enable_shared_from_this<RouterEditor> {
public:
    explicit RouterEditor(std::string path);
    ~RouterEditor();
    RouterEditor(const RouterEditor&) = delete;
    RouterEditor& operator=(const RouterEditor&) = delete;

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

    /// With `toolbar` the toolbar is the top of the body (an entity tab has no window toolbar); else `Toolbar()` is for the window.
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
    [[nodiscard]] ae::Widget BuildRoutesPane();
    [[nodiscard]] ae::Widget BuildInputsPane();
    [[nodiscard]] ae::Widget BuildTestPane();
    [[nodiscard]] ae::Widget BuildProblemsPane();

    void Refresh();
    void RebuildRoutesTable();
    void RebuildTestStrip();
    void RunTest();
    void OpenWinningDatabase();
    void SetStatus(const std::string& text, bool problem = false);
    void Changed() {
        ++m_revision;
    }
    /// What an edit of the document answered: a refusal goes to the status line, an accepted edit shows.
    void Report(const std::string& refusal);

    [[nodiscard]] std::string CellText(int row, int column) const;
    void CellClicked(int row, int column, float x, float y);
    void ShowCellMenu(int row, int input, float x, float y);
    void ShowRowMenu(int row, float x, float y);
    void ShowResultMenu(int row, float x, float y);
    void ShowInputMenu(int input, float x, float y);

    void AskText(const std::string& title, const std::string& label, const std::string& initial, const std::string& accept,
                 std::function<void(const std::string&)> onAccepted);
    void PickValuesDialog(int row, int input, RouterCellOp op);
    void RangeDialog(int row, int input, RouterCellOp op);
    void AddInputDialog();
    void AddValueDialog(int input);
    void FillDialog();

    [[nodiscard]] std::vector<std::string> ProjectDatabases() const;
    [[nodiscard]] std::vector<std::string> ProjectRouters() const;
    void LoadProjectRouters();

    std::string m_path;
    RouterDocument m_document;
    std::string m_error;
    std::function<void()> m_onClosed;
    std::function<void(bool)> m_onDirty;
    bool m_closeAsked = false;
    bool m_shownDirty = false;

    std::uint64_t m_revision = 1U;
    std::uint64_t m_shownRevision = 0U;
    /// What the table's columns and the test strip were built from; a change rebuilds them.
    std::string m_structure;
    bool m_testStale = true;

    // The inputs the test strip gives; one missing from the map is "not set".
    std::map<std::string, double> m_testInputs;
    RouterTestResult m_test;
    std::vector<RouterProblem> m_problemList;
    std::map<std::string, std::shared_ptr<const Router>> m_projectRouters;

    ae::Widget m_saveButton;
    ae::Widget m_undoButton;
    ae::Widget m_redoButton;
    ae::Widget m_routesHolder;
    ae::Table m_routes;
    ae::Table m_inputs;
    ae::Widget m_testRows;
    ae::Widget m_testResult;
    ae::Table m_problems;
    ae::Widget m_problemSummary;
    ae::Widget m_status;
};

} // namespace AE::PoseDrive
