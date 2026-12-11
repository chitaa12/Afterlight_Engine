/* Copyright (c) 2026 Westward Studio. All Rights Reserved. */

#ifndef AE_UI_H
#define AE_UI_H

/*
 * ae.ui.v1 - retained widgets.
 *
 * Capability: "ae.editor.ui". Editor only. UI thread only.
 *
 * A plugin builds its panels out of the editor's own widgets, by handle: it creates a widget, sets its properties,
 * puts it in a parent and listens for its events. The editor draws and lays it out, so a plugin looks like the editor
 * (same theme, scale, fonts, accessibility) with no drawing code of its own.
 *
 * A handle is valid until the widget is released or the plugin unloads. A widget put into a parent is kept alive by
 * the parent; the plugin's own handle to it stays valid until released. Releasing a widget that is still in a parent
 * leaves it there. Every widget the plugin made goes when the plugin unloads.
 *
 * Callbacks run on the UI thread, inside a frame. A callback may change widgets; it must not unload the plugin.
 */

#include "ae_plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AE_SERVICE_UI "ae.ui.v1"
#define AE_CAPABILITY_EDITOR_UI "ae.editor.ui"

typedef uint64_t AeWidget; /* 0 is no widget */

typedef int32_t AeWidgetKind;
#define AE_WIDGET_VBOX 1       /* children stacked top to bottom */
#define AE_WIDGET_HBOX 2       /* children left to right */
#define AE_WIDGET_PANEL 3      /* one child, on the panel background, with a border */
#define AE_WIDGET_SPLITTER_H 4 /* children side by side with draggable dividers */
#define AE_WIDGET_SPLITTER_V 5
#define AE_WIDGET_SCROLL 6 /* one child, scrolls when larger */
#define AE_WIDGET_LABEL 7
#define AE_WIDGET_BUTTON 8
#define AE_WIDGET_TOOL_BUTTON 9 /* a flat button for a toolbar; icon, optional text */
#define AE_WIDGET_TEXT_INPUT 10
#define AE_WIDGET_CHECKBOX 11
#define AE_WIDGET_COMBO 12
#define AE_WIDGET_SLIDER 13
#define AE_WIDGET_PROGRESS 14
#define AE_WIDGET_SEPARATOR 15
#define AE_WIDGET_SEGMENTED 16 /* a row of exclusive choices */
#define AE_WIDGET_TABLE 17     /* rows and columns; the plugin answers for the cells */
#define AE_WIDGET_TIMELINE 19 /* v2: read-only time tracks with a normalized scrubber */
#define AE_WIDGET_STACK 18     /* children on top of each other, one shown (AE_NUM_SELECTED) */

/* Text properties (setText / getText). */
typedef int32_t AeTextProp;
#define AE_TEXT_VALUE 1       /* label text, button text, input text, checkbox text */
#define AE_TEXT_PLACEHOLDER 2 /* an empty input's hint */
#define AE_TEXT_TOOLTIP 3
#define AE_TEXT_ICON 4 /* by name: "save", "undo", "redo", "play", "close", "plus", "trash", "settings", ... */
#define AE_TEXT_ITEMS 5 /* combo / segmented: choices separated by '\n' */
#define AE_TEXT_FONT 6  /* "regular", "small", "semibold", "title" */
#define AE_TEXT_COLOR 7 /* a theme colour by name: "text", "dim", "error", "accent" */

/* Number properties (setNumber / getNumber). Booleans are 0 / 1. */
typedef int32_t AeNumberProp;
#define AE_NUM_VALUE 1    /* slider, progress (0..1) */
#define AE_NUM_MIN 2      /* slider */
#define AE_NUM_MAX 3      /* slider */
#define AE_NUM_CHECKED 4  /* checkbox, toggle buttons */
#define AE_NUM_ENABLED 5
#define AE_NUM_VISIBLE 6
#define AE_NUM_SELECTED 7 /* combo, segmented, stack: the index */
#define AE_NUM_SPACING 8  /* boxes: the gap between children */
#define AE_NUM_PADDING 9  /* boxes, panels: the same on every side */
#define AE_NUM_ROWS 10    /* table: how many rows */
#define AE_NUM_FIXED_WIDTH 11
#define AE_NUM_FIXED_HEIGHT 12
#define AE_NUM_MIN_WIDTH 13
#define AE_NUM_MIN_HEIGHT 14
#define AE_NUM_STYLE 15 /* buttons: 0 default, 1 primary, 2 flat, 3 toolbar */
#define AE_NUM_SORTABLE 16 /* table: 1 (the default) lets a header click sort the rows, 0 keeps the order the plugin gives */

#define AE_ALIGN_FILL 0
#define AE_ALIGN_START 1
#define AE_ALIGN_CENTER 2
#define AE_ALIGN_END 3

/* How a child sits in its parent. */
typedef struct AeSlot {
    uint32_t structSize;
    float stretch; /* 0: its own size; > 0: shares what is left, in proportion */
    float marginLeft, marginTop, marginRight, marginBottom;
    int32_t halign; /* AE_ALIGN_* */
    int32_t valign;
    /* Splitter panes: the size it starts at (0: share), and its least. */
    float paneSize;
    float paneMinSize;
} AeSlot;

typedef int32_t AeEventKind;
#define AE_EVENT_CLICK 1    /* button */
#define AE_EVENT_CHANGED 2  /* input text edited (text), checkbox (value 0/1), combo / segmented (row = index), slider (value) */
#define AE_EVENT_COMMIT 3   /* input: Enter or focus lost (text); slider: released (value) */
#define AE_EVENT_SELECT 4   /* table: selection changed; v3 timeline: track index and stable id in text */
#define AE_EVENT_ACTIVATE 5 /* table: double click / Enter on a row (row; column when it was a click, else -1) */
#define AE_EVENT_CONTEXT 6  /* table: right click (row, column, x, y) */
#define AE_EVENT_CELL 7     /* table: left click on a cell (row, column, x, y) */

typedef struct AeUiEvent {
    uint32_t structSize;
    AeEventKind kind;
    AeWidget widget;
    int32_t row;
    int32_t column;
    float value;
    float x, y; /* window coordinates */
    const char* text; /* valid for the call only */
} AeUiEvent;

typedef void (*AeUiCallback)(void* user, const AeUiEvent* event);

typedef struct AeUiColumn {
    uint32_t structSize;
    const char* id;
    const char* title;
    float width;
    float minWidth;
    int32_t halign;   /* AE_ALIGN_START / CENTER */
} AeUiColumn;

/* A table asks the plugin for what a cell says: copy it to `buffer` (NUL-terminated, cut to `capacity`) and return the
 * size it needs, NUL included. */
typedef uint32_t (*AeUiCellTextFn)(void* user, int32_t row, int32_t column, char* buffer, uint32_t capacity);

typedef struct AeUiMenuItem {
    uint32_t structSize;
    const char* label; /* NULL with `separator` set */
    const char* shortcut;
    const char* icon;
    int32_t enabled;
    int32_t separator;
    void (*invoke)(void* user);
    void* user;
    const struct AeUiMenuItem* children; /* a submenu when childCount > 0 */
    uint32_t childCount;
} AeUiMenuItem;

typedef struct AeUiDialogButton {
    uint32_t structSize;
    const char* label;
    int32_t primary;
    void (*invoke)(void* user);
    void* user;
} AeUiDialogButton;

typedef struct AeUiTimelineSpan {
    uint32_t structSize;
    uint32_t track;
    double startSeconds, endSeconds; /* equal endpoints draw an event marker */
    const char* label; /* copied by the host, optional */
    int32_t accent; /* 0 neutral, 1 animation, 2 decision */
} AeUiTimelineSpan;

typedef struct AeUiTimelineTrack {
    uint32_t structSize;
    const char* id; /* unique stable key; expansion and selection survive updates with the same key */
    const char* label;
    int32_t parent; /* -1 for a root; otherwise an earlier track index */
    int32_t expandedByDefault;
} AeUiTimelineTrack;

typedef struct AeUiService {
    AeServiceHeader header;

    /* Makes a widget. 0 for an unknown kind. */
    AeWidget (*create)(const AeHost* host, AeWidgetKind kind);
    /* Lets go of the plugin's handle. The widget lives on while a parent holds it. */
    void (*release)(const AeHost* host, AeWidget widget);
    /* Puts `child` in `parent` (after the others). `slot` may be NULL for the defaults. */
    AeResult (*add)(const AeHost* host, AeWidget parent, AeWidget child, const AeSlot* slot);
    /* Takes every child out of a box, splitter, stack or panel. */
    AeResult (*clear)(const AeHost* host, AeWidget parent);

    AeResult (*setText)(const AeHost* host, AeWidget widget, AeTextProp prop, const char* text);
    /* Copies a text property out like the cell text (size needed, NUL included; 0 when it has none). */
    uint32_t (*getText)(const AeHost* host, AeWidget widget, AeTextProp prop, char* buffer, uint32_t capacity);
    AeResult (*setNumber)(const AeHost* host, AeWidget widget, AeNumberProp prop, double value);
    AeResult (*getNumber)(const AeHost* host, AeWidget widget, AeNumberProp prop, double* value);

    /* Listens for an event of a widget (one callback per kind; NULL removes it). */
    AeResult (*setCallback)(const AeHost* host, AeWidget widget, AeEventKind kind, AeUiCallback callback, void* user);
    /* Calls `destroy(user)` when the widget itself is gone (not when the plugin releases its handle), so what the
     * callbacks' `user` pointers point at can be freed. Not called when the plugin unloads first: free those with
     * AeHost::onUnload. Any number may be added. */
    AeResult (*addDestroyHandler)(const AeHost* host, AeWidget widget, void (*destroy)(void* user), void* user);

    /* Tables. */
    AeResult (*tableSetColumns)(const AeHost* host, AeWidget table, const AeUiColumn* columns, uint32_t count);
    AeResult (*tableSetCellText)(const AeHost* host, AeWidget table, AeUiCellTextFn callback, void* user);
    /* The selected rows (model rows): copies up to `capacity` of them and returns how many are selected. */
    uint32_t (*tableSelection)(const AeHost* host, AeWidget table, int32_t* rows, uint32_t capacity);
    AeResult (*tableRefresh)(const AeHost* host, AeWidget table); /* the cells changed */

    /* Popups. They show over the window the plugin's widgets are in, at window coordinates (or by the anchor). */
    AeResult (*showMenu)(const AeHost* host, const AeUiMenuItem* items, uint32_t count, float x, float y);
    /* A menu with a search field, under `anchor` (a widget). */
    AeResult (*showSearchMenu)(const AeHost* host, const AeUiMenuItem* items, uint32_t count, AeWidget anchor,
                               const char* placeholder);
    /* A modal dialog around `content`; each button closes it after its callback. */
    AeResult (*showDialog)(const AeHost* host, const char* title, AeWidget content, const AeUiDialogButton* buttons,
                           uint32_t buttonCount, float width);
    /* v2: names and spans are copied. Times are in seconds; widget VALUE and events are normalized 0..1. */
    AeResult (*timelineSetTracks)(const AeHost* host, AeWidget widget, double startSeconds, double endSeconds,
                                  const char* const* trackNames, uint32_t trackCount,
                                  const AeUiTimelineSpan* spans, uint32_t spanCount);
    /* v3: build an expandable track tree. The span track indexes refer to the tracks array, not visible rows. */
    AeResult (*timelineSetHierarchy)(const AeHost* host, AeWidget widget, double startSeconds, double endSeconds,
                                     const AeUiTimelineTrack* tracks, uint32_t trackCount,
                                     const AeUiTimelineSpan* spans, uint32_t spanCount);
} AeUiService;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AE_UI_H */
