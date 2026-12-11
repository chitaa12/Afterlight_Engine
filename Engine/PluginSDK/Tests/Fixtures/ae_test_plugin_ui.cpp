// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// Fixture for the editor's plugin services tests: an ABI 3 plugin that builds a small panel through "ae.ui.v1" and
// reports what it did and what the editor told it through "ae.report.v1". Plain C ABI only.

#include "ae_ui.h"

#include <cstddef>
#include <cstdio>

namespace {

struct ReportService {
    AeServiceHeader header;
    void (*note)(const char* what);
};

const ReportService* g_report = nullptr;
const AeUiService* g_ui = nullptr;
const AeHost* g_host = nullptr;
AeWidget g_hierarchy = 0U;
const AeUiTimelineTrack kTree[] = {
    {sizeof(AeUiTimelineTrack), "actor", "Actor", -1, 1},
    {sizeof(AeUiTimelineTrack), "graph", "Graph", 0, 1},
    {sizeof(AeUiTimelineTrack), "clip", "Clip", 1, 0},
};
const AeUiTimelineSpan kSpan{sizeof(AeUiTimelineSpan), 2U, 2.0, 6.0, "Run", 1};

void Note(const char* what) {
    if (g_report != nullptr && g_report->note != nullptr) {
        g_report->note(what);
    }
}

void NoteResult(const char* what, const bool ok) {
    char line[128];
    std::snprintf(line, sizeof(line), "%s: %s", what, ok ? "ok" : "refused");
    Note(line);
}

void OnEvent(void*, const AeUiEvent* event) {
    char line[160];
    std::snprintf(line, sizeof(line), "event %d row=%d value=%g text=%s", static_cast<int>(event->kind),
                  static_cast<int>(event->row), static_cast<double>(event->value), event->text != nullptr ? event->text : "");
    Note(line);
}

void OnHierarchySelect(void* user, const AeUiEvent* event) {
    OnEvent(user, event);
    // Emulate an advancing trace refreshing its tracks. The UI must keep a user's disclosure choice.
    g_ui->timelineSetHierarchy(g_host, g_hierarchy, 2.0, 6.0, kTree, 3U, &kSpan, 1U);
}

uint32_t CellText(void*, const int32_t row, const int32_t column, char* buffer, const uint32_t capacity) {
    char text[32];
    const int size = std::snprintf(text, sizeof(text), "r%dc%d", static_cast<int>(row), static_cast<int>(column));
    if (buffer != nullptr && capacity > 0U) {
        std::snprintf(buffer, capacity, "%s", text);
    }
    return static_cast<uint32_t>(size + 1);
}

void MenuPicked(void*) {
    Note("menu picked");
}

const char* const kCapabilities[] = {"ae.editor.ui"};

int32_t Initialize(const AeHost* host) {
    g_host = host;
    g_report = static_cast<const ReportService*>(host->getService(host, "ae.report.v1"));
    g_ui = static_cast<const AeUiService*>(host->getService(host, AE_SERVICE_UI));
    if (g_ui == nullptr) {
        return 1;
    }
    NoteResult("unknown kind", g_ui->create(host, 99) == 0U);

    const AeWidget root = g_ui->create(host, AE_WIDGET_VBOX);
    const AeWidget label = g_ui->create(host, AE_WIDGET_LABEL);
    const AeWidget button = g_ui->create(host, AE_WIDGET_BUTTON);
    const AeWidget input = g_ui->create(host, AE_WIDGET_TEXT_INPUT);
    const AeWidget combo = g_ui->create(host, AE_WIDGET_COMBO);
    const AeWidget slider = g_ui->create(host, AE_WIDGET_SLIDER);
    const AeWidget table = g_ui->create(host, AE_WIDGET_TABLE);
    if (root == 0U || label == 0U || button == 0U || input == 0U || combo == 0U || slider == 0U || table == 0U) {
        return 2;
    }
    g_ui->setText(host, label, AE_TEXT_VALUE, "Hello");
    g_ui->setText(host, button, AE_TEXT_VALUE, "Go");
    g_ui->setText(host, button, AE_TEXT_ICON, "play");
    NoteResult("bad icon", g_ui->setText(host, button, AE_TEXT_ICON, "no-such-icon") == AE_OK);
    g_ui->setText(host, combo, AE_TEXT_ITEMS, "a\nb\nc");
    g_ui->setNumber(host, slider, AE_NUM_MIN, 10.0);
    g_ui->setNumber(host, slider, AE_NUM_MAX, 20.0);
    g_ui->setNumber(host, slider, AE_NUM_VALUE, 15.0);

    NoteResult("click on a label", g_ui->setCallback(host, label, AE_EVENT_CLICK, &OnEvent, nullptr) == AE_OK);
    g_ui->setCallback(host, button, AE_EVENT_CLICK, &OnEvent, nullptr);
    g_ui->setCallback(host, input, AE_EVENT_COMMIT, &OnEvent, nullptr);
    g_ui->setCallback(host, combo, AE_EVENT_CHANGED, &OnEvent, nullptr);
    g_ui->setCallback(host, table, AE_EVENT_ACTIVATE, &OnEvent, nullptr);

    AeUiColumn columns[2]{};
    columns[0] = {sizeof(AeUiColumn), "a", "A", 80.0F, 40.0F, AE_ALIGN_START};
    columns[1] = {sizeof(AeUiColumn), "b", "B", 80.0F, 40.0F, AE_ALIGN_CENTER};
    NoteResult("columns", g_ui->tableSetColumns(host, table, columns, 2U) == AE_OK);
    NoteResult("columns again", g_ui->tableSetColumns(host, table, columns, 2U) == AE_OK);
    g_ui->tableSetCellText(host, table, &CellText, nullptr);
    g_ui->setNumber(host, table, AE_NUM_ROWS, 3.0);

    AeSlot grow{};
    grow.structSize = sizeof(grow);
    grow.stretch = 1.0F;
    NoteResult("add label", g_ui->add(host, root, label, nullptr) == AE_OK);
    g_ui->add(host, root, button, nullptr);
    g_ui->add(host, root, input, nullptr);
    g_ui->add(host, root, combo, nullptr);
    g_ui->add(host, root, slider, nullptr);
    g_ui->add(host, root, table, &grow);
    NoteResult("a box in itself", g_ui->add(host, root, root, nullptr) == AE_OK);
    NoteResult("a label in a label", g_ui->add(host, label, button, nullptr) == AE_OK);

    if (g_ui->header.version >= 2U && g_ui->header.structSize >= offsetof(AeUiService, timelineSetHierarchy)) {
        const AeWidget timeline = g_ui->create(host, AE_WIDGET_TIMELINE);
        const char* names[] = {"Recorded pose", "Animation"};
        AeUiTimelineSpan span{sizeof(AeUiTimelineSpan), 1U, 2.0, 6.0, "Sprint", 1};
        NoteResult("timeline tracks", g_ui->timelineSetTracks(host, timeline, 2.0, 6.0, names, 2U, &span, 1U) == AE_OK);
        span.track = 2U;
        NoteResult("bad timeline track", g_ui->timelineSetTracks(host, timeline, 2.0, 6.0, names, 2U, &span, 1U) == AE_OK);
        span.track = 1U;
        span.endSeconds = 7.0;
        NoteResult("bad timeline time", g_ui->timelineSetTracks(host, timeline, 2.0, 6.0, names, 2U, &span, 1U) == AE_OK);
        g_ui->setCallback(host, timeline, AE_EVENT_CHANGED, &OnEvent, nullptr);
        g_ui->setCallback(host, timeline, AE_EVENT_COMMIT, &OnEvent, nullptr);
        g_ui->add(host, root, timeline, nullptr);
    }
    if (g_ui->header.version >= 3U && g_ui->header.structSize >= sizeof(AeUiService)) {
        g_hierarchy = g_ui->create(host, AE_WIDGET_TIMELINE);
        NoteResult("timeline hierarchy", g_ui->timelineSetHierarchy(host, g_hierarchy, 2.0, 6.0, kTree, 3U, &kSpan, 1U) == AE_OK);
        auto broken = kTree[0];
        broken.parent = 0;
        NoteResult("bad hierarchy parent", g_ui->timelineSetHierarchy(host, g_hierarchy, 2.0, 6.0, &broken, 1U, nullptr, 0U) == AE_OK);
        const AeUiTimelineTrack duplicate[]{kTree[0], kTree[0]};
        NoteResult("duplicate hierarchy id", g_ui->timelineSetHierarchy(host, g_hierarchy, 2.0, 6.0, duplicate, 2U, nullptr, 0U) == AE_OK);
        g_ui->setCallback(host, g_hierarchy, AE_EVENT_SELECT, &OnHierarchySelect, nullptr);
        g_ui->add(host, root, g_hierarchy, nullptr);
    }

    // Handles the plugin let go of keep working in their parent.
    g_ui->release(host, label);
    char line[64];
    std::snprintf(line, sizeof(line), "root=%llu", static_cast<unsigned long long>(root));
    Note(line);

    const AeUiMenuItem items[] = {
        {sizeof(AeUiMenuItem), "Pick", nullptr, nullptr, 1, 0, &MenuPicked, nullptr, nullptr, 0U},
    };
    NoteResult("menu without an application", g_ui->showMenu(host, items, 1U, 0.0F, 0.0F) == AE_OK);
    return 0;
}

void Shutdown(const AeHost*) {
    Note("shutdown");
}

const AePluginDescriptor kDescriptor{
    AE_PLUGIN_ABI_VERSION,
    static_cast<uint32_t>(sizeof(AePluginDescriptor)),
    "ae.test-ui",
    "UI Fixture Plugin",
    1U,
    0U,
    0U,
    0U,
    AE_ENGINE_PROTOCOL_VERSION,
    kCapabilities,
    1U,
    &Initialize,
    &Shutdown,
};

} // namespace

extern "C" AE_PLUGIN_EXPORT const AePluginDescriptor* AeNativePluginEntry() {
    return &kDescriptor;
}
