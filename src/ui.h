#pragma once

#include "policy.h"

#define UI_WIDTH 776
#define UI_HEIGHT 604
#define CAPACITY 3700
#define LOG_SIZE 40
#define PROC_PAGE_ROWS 9
#define HISTORY_ROWS 6

enum { OVERVIEW, PROCESSES, HISTORY, SETTINGS };

enum {
    CLEAN = 100,
    AUTO,
    UNIT,
    VALUE,
    SAVE,
    MODE,
    SECONDS,
    CRITICAL,
    DELAY,
    COOLDOWN,
    FULLSCREEN,
    AUTOSTART,
    THEME,
    ANIMATION,
    GROUP,
    SORT,
    PREV,
    NEXT,
    RANGE,
    EDIT_RULE,
    HOME_AUTO,
    RECORDS,
    GUARDS,
    PRIOR,
    LATER,
    ADAPTIVE,
    TAB = 150,
    ROW = 160
};

enum { SAMPLE_TIMER = 1, CHART_TIMER, HOVER_TIMER, FEEDBACK_TIMER };

typedef struct {
    ULONGLONG tick;
    DWORD tenths;
} SamplePoint;

typedef struct {
    SYSTEMTIME time;
    DWORD mode, before, after, error, automatic, measured;
} LogEntry;

typedef struct {
    UINT count;
    LogEntry rows[LOG_SIZE];
} History;

typedef struct {
    HWND window, flyout;
    UINT dpi, page, page_offset, history_offset, range;
    BOOL elevated, in_tray, busy, authorizing, grouped, ascending, guards_only;
    BOOL dark, startup, draft_startup, valid;
    Settings settings, draft;
    Protection protection;
    Monitor monitor;
    MemorySample sample;
    ProcessTable processes;
    UINT percent, interval, sample_count, tail;
    SamplePoint points[CAPACITY];
    History history;
    WCHAR feedback[160];
    ULONGLONG compressed;
    BOOL has_compressed;
} App;

extern App app;
extern const WCHAR *const mode_names[3];
extern const WCHAR *const theme_names[3];
extern const WCHAR *const motion_names[3];

void format_value(WCHAR *text, DWORD value, BOOL decimal);
void format_size(WCHAR *text, ULONGLONG bytes);
void ui_init(void);
void ui_destroy(void);
void ui_layout(UINT dpi);
void ui_theme(void);
void ui_reload(void);
void ui_refresh(void);
void ui_paint(HWND window, HDC provided);
void ui_draw(const DRAWITEMSTRUCT *item);
LRESULT ui_edit(HDC dc);
void ui_release_cache(void);
void ui_tray_panel(HDC dc, RECT rect);
void ui_motion(void);
void ui_hover(int x, int y);
HICON ui_icon(UINT percent);
void ui_clear_icons(void);
