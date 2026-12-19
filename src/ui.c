#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include "ui.h"

const WCHAR *const mode_names[] = {L"轻度", L"标准", L"深度"};
const WCHAR *const theme_names[] = {L"跟随系统", L"浅色", L"深色"};
const WCHAR *const motion_names[] = {L"仅采样时", L"省电", L"流畅"};

typedef struct {
    COLORREF base, card, field, edge, text, muted, accent, purple, mint, gold, hint, red;
} Palette;

static Palette c;

enum { SMALL, BODY, MEDIUM, TITLE, VALUE_FONT, LARGE, FONT_COUNT };

typedef struct {
    UINT id, page;
    int x, y, w, h;
    const WCHAR *name;
} Control;

#define ALL_PAGES 9
static const Control items[] = {
    {TAB, ALL_PAGES, 20, 6, 78, 46, L"概览"},
    {TAB + 1, ALL_PAGES, 104, 6, 78, 46, L"进程"},
    {TAB + 2, ALL_PAGES, 188, 6, 78, 46, L"历史"},
    {TAB + 3, ALL_PAGES, 272, 6, 78, 46, L"设置"},
    {CLEAN, ALL_PAGES, 626, 10, 128, 36, L"立即优化"},
    {HOME_AUTO, OVERVIEW, 334, 429, 44, 25, L"自动优化"},
    {EDIT_RULE, OVERVIEW, 38, 504, 92, 28, L"编辑规则"},
    {RECORDS, OVERVIEW, 418, 504, 96, 28, L"查看历史"},
    {GROUP, PROCESSES, 353, 70, 115, 32, L"合并同名"},
    {GUARDS, PROCESSES, 478, 70, 121, 32, L"保护名单"},
    {SORT, PROCESSES, 609, 70, 145, 32, L"内存排序"},
    {PREV, PROCESSES, 590, 515, 75, 31, L"上一页"},
    {NEXT, PROCESSES, 676, 515, 78, 31, L"下一页"},
    {RANGE, HISTORY, 602, 75, 132, 28, L"时间范围"},
    {PRIOR, HISTORY, 590, 516, 75, 31, L"上一页"},
    {LATER, HISTORY, 676, 516, 78, 31, L"下一页"},
    {AUTO, SETTINGS, 682, 85, 46, 24, L"自动优化"},
    {MODE, SETTINGS, 175, 139, 115, 31, L"优化模式"},
    {UNIT, SETTINGS, 312, 139, 125, 31, L"阈值单位"},
    {VALUE, SETTINGS, 454, 142, 70, 24, L"阈值"},
    {SECONDS, SETTINGS, 635, 142, 54, 24, L"持续秒数"},
    {ADAPTIVE, SETTINGS, 169, 217, 46, 24, L"高负载深度优化"},
    {CRITICAL, SETTINGS, 454, 217, 70, 24, L"深度优化阈值"},
    {DELAY, SETTINGS, 635, 217, 54, 24, L"高负载持续秒数"},
    {COOLDOWN, SETTINGS, 189, 297, 57, 24, L"冷却分钟数"},
    {FULLSCREEN, SETTINGS, 683, 297, 45, 24, L"全屏时暂停"},
    {THEME, SETTINGS, 146, 385, 133, 33, L"主题"},
    {ANIMATION, SETTINGS, 384, 385, 117, 33, L"曲线动画"},
    {AUTOSTART, SETTINGS, 682, 390, 46, 24, L"登录启动"},
    {SAVE, SETTINGS, 617, 503, 137, 37, L"应用设置"},
};

static struct {
    HWND controls[ROW + PROC_PAGE_ROWS];
    HFONT font[FONT_COUNT];
    HBRUSH field;
    HDC back;
    HBITMAP surface;
    HGDIOBJ original;
    HICON icons[PROC_PAGE_ROWS];
    DWORD pids[PROC_PAGE_ROWS];
    ULONGLONG births[PROC_PAGE_ROWS];
    int hover;
    ULONGLONG frame;
    UINT motion_ms;
} ui;

void format_value(WCHAR *text, DWORD value, BOOL decimal) {
    if (decimal && value % 10) {
        wsprintfW(text, L"%lu.%lu", value / 10, value % 10);
    } else {
        wsprintfW(text, L"%lu", decimal ? value / 10 : value);
    }
}

void format_size(WCHAR *text, ULONGLONG bytes) {
    if (bytes < GIB) {
        wsprintfW(text, L"%lu MiB", (DWORD)((bytes + MIB / 2) / MIB));
    } else {
        DWORD t = (DWORD)((bytes * 10 + GIB / 2) / GIB);
        wsprintfW(text, L"%lu.%lu GiB", t / 10, t % 10);
    }
}

static void rule_text(WCHAR *text, const Settings *s) {
    WCHAR value[20];
    format_value(value, s->threshold, s->unit);
    wsprintfW(text, L"%s %s%s，持续 %lu 秒", s->unit ? L"已用" : L"使用率", value, s->unit ? L" GiB" : L"%",
              s->seconds);
}

static int px(int n) {
    return MulDiv(n, app.dpi, 96);
}

static RECT box(int x, int y, int w, int h) {
    return (RECT){px(x), px(y), px(x + w), px(y + h)};
}

static COLORREF mix(COLORREF a, COLORREF b, int t) {
    return RGB((GetRValue(a) * (255 - t) + GetRValue(b) * t) / 255,
               (GetGValue(a) * (255 - t) + GetGValue(b) * t) / 255,
               (GetBValue(a) * (255 - t) + GetBValue(b) * t) / 255);
}

static void fill(HDC dc, RECT r, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, GetStockObject(DC_BRUSH));
}

static void card(HDC dc, RECT r, int radius, COLORREF bg, COLORREF edge) {
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, bg);
    SetDCPenColor(dc, edge);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, px(2 * radius), px(2 * radius));
    SelectObject(dc, brush);
    SelectObject(dc, pen);
}

static void label(HDC dc, RECT r, const WCHAR *str, int font, COLORREF color, UINT align) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HGDIOBJ previous = SelectObject(dc, ui.font[font]);
    DrawTextW(dc, str, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
    SelectObject(dc, previous);
}

#define left(dc, x, y, w, h, s, f, color) label(dc, box(x, y, w, h), s, f, color, DT_LEFT)
#define right(dc, x, y, w, h, s, f, color) label(dc, box(x, y, w, h), s, f, color, DT_RIGHT)

static void circle(HDC dc, int x, int y, int size, COLORREF color) {
    card(dc, box(x, y, size, size), size, color, color);
}

static BOOL is_edit(UINT id) {
    return id == VALUE || id == SECONDS || id == CRITICAL || id == DELAY || id == COOLDOWN;
}

static void set_number(UINT id, DWORD n, BOOL decimal) {
    WCHAR buf[24];
    format_value(buf, n, decimal);
    SetWindowTextW(ui.controls[id], buf);
}

static void animation_timer(void) {
    UINT interval = 0;
    if (app.page == OVERVIEW && !app.in_tray && app.settings.motion && app.sample_count > 1) {
        interval = app.settings.motion == 2 ? 16 : max(20, 60000 / px(682));
    }
    if (interval != ui.motion_ms) {
        KillTimer(app.window, CHART_TIMER);
        ui.motion_ms = interval;
        if (interval) {
            SetTimer(app.window, CHART_TIMER, interval, NULL);
        }
    }
}

void ui_theme(void) {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    app.dark = app.settings.theme ? app.settings.theme == 2 : !light;
    if (app.dark) {
        c = (Palette){RGB(27, 29, 33),    RGB(36, 39, 45),    RGB(46, 49, 56),    RGB(56, 60, 69),
                      RGB(240, 242, 249), RGB(173, 181, 198), RGB(108, 201, 255), RGB(173, 149, 255),
                      RGB(84, 212, 176),  RGB(251, 192, 98),  RGB(97, 149, 216),  RGB(255, 133, 126)};
    } else {
        c = (Palette){RGB(242, 245, 249), RGB(255, 255, 255), RGB(246, 248, 251), RGB(218, 224, 234),
                      RGB(28, 37, 54),    RGB(86, 99, 121),   RGB(0, 101, 185),   RGB(119, 84, 208),
                      RGB(13, 138, 109),  RGB(191, 117, 15),  RGB(74, 151, 210),  RGB(185, 53, 53)};
    }
    if (ui.field) {
        DeleteObject(ui.field);
    }
    ui.field = CreateSolidBrush(c.field);
    DWORD backdrop = 2, rounded = 2;
    DwmSetWindowAttribute(app.window, 20, &app.dark, sizeof(app.dark));
    DwmSetWindowAttribute(app.window, 35, &c.base, sizeof(c.base));
    DwmSetWindowAttribute(app.window, 33, &rounded, sizeof(rounded));
    DwmSetWindowAttribute(app.window, 38, &backdrop, sizeof(backdrop));
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void ui_clear_icons(void) {
    for (int i = 0; i < PROC_PAGE_ROWS; ++i) {
        if (ui.icons[i]) {
            DestroyIcon(ui.icons[i]);
        }
        ui.icons[i] = NULL;
        ui.pids[i] = 0;
        ui.births[i] = 0;
    }
}

void ui_release_cache(void) {
    KillTimer(app.window, CHART_TIMER);
    ui.motion_ms = 0;
    if (ui.back) {
        SelectObject(ui.back, ui.original);
        DeleteObject(ui.surface);
        DeleteDC(ui.back);
        ui.back = NULL;
    }
}

void ui_destroy(void) {
    ui_release_cache();
    ui_clear_icons();
    if (ui.field) {
        DeleteObject(ui.field);
    }
    for (int i = 0; i < FONT_COUNT; ++i) {
        DeleteObject(ui.font[i]);
    }
}

void ui_layout(UINT dpi) {
    app.dpi = dpi ? dpi : 96;
    ui_release_cache();
    static const int sizes[FONT_COUNT] = {13, 14, 15, 19, 23, 42};
    HFONT old[FONT_COUNT];
    for (int i = 0; i < FONT_COUNT; ++i) {
        old[i] = ui.font[i];
        ui.font[i] = CreateFontW(
            -px(sizes[i]), 0, 0, 0, i == MEDIUM || i == TITLE || i == VALUE_FONT ? FW_SEMIBOLD : FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    }
    for (UINT i = 0; i < ARRAYSIZE(items); ++i) {
        const Control *ctl = &items[i];
        HWND child = ui.controls[ctl->id];
        SendMessageW(child, WM_SETFONT, (WPARAM)ui.font[BODY], FALSE);
        MoveWindow(child, px(ctl->x), px(ctl->y), px(ctl->w), px(ctl->h), FALSE);
    }
    for (int i = 0; i < PROC_PAGE_ROWS; ++i) {
        MoveWindow(ui.controls[ROW + i], px(26), px(155 + i * 38), px(724), px(38), FALSE);
    }
    for (int i = 0; i < FONT_COUNT; ++i) {
        if (old[i]) {
            DeleteObject(old[i]);
        }
    }
    ui_refresh();
}

void ui_init(void) {
    ui.hover = -1;
    for (UINT i = 0; i < ARRAYSIZE(items); ++i) {
        const Control *ctl = &items[i];
        BOOL edit = is_edit(ctl->id);
        HWND child =
            CreateWindowExW(0, edit ? L"EDIT" : L"BUTTON", edit ? L"" : ctl->name,
                            WS_CHILD | WS_TABSTOP | (edit ? ES_AUTOHSCROLL | ES_CENTER : BS_OWNERDRAW), 0,
                            0, 0, 0, app.window, (HMENU)(UINT_PTR)ctl->id, GetModuleHandleW(NULL), NULL);
        ui.controls[ctl->id] = child;
        if (edit) {
            SendMessageW(child, EM_SETLIMITTEXT, 10, 0);
        }
    }
    for (int i = 0; i < PROC_PAGE_ROWS; ++i) {
        ui.controls[ROW + i] =
            CreateWindowExW(0, L"BUTTON", L"进程详情", WS_CHILD | WS_TABSTOP | BS_OWNERDRAW | BS_NOTIFY, 0,
                            0, 0, 0, app.window, (HMENU)(UINT_PTR)(ROW + i), GetModuleHandleW(NULL), NULL);
    }
    ui_theme();
    ui_layout(app.dpi);
    ui_reload();
}

void ui_reload(void) {
    ui.hover = -1;
    Settings *s = &app.draft;
    set_number(VALUE, s->threshold, s->unit);
    set_number(SECONDS, s->seconds, FALSE);
    set_number(CRITICAL, s->critical, FALSE);
    set_number(DELAY, s->delay, FALSE);
    set_number(COOLDOWN, s->cooldown, FALSE);
    for (UINT i = 0; i < ARRAYSIZE(items); ++i) {
        const Control *ctl = &items[i];
        ShowWindow(ui.controls[ctl->id],
                   ctl->page == app.page || ctl->page == ALL_PAGES ? SW_SHOWNA : SW_HIDE);
    }
    ui_refresh();
}

void ui_refresh(void) {
    if (app.in_tray) {
        return;
    }
    animation_timer();
    EnableWindow(ui.controls[CLEAN], !app.busy);
    EnableWindow(ui.controls[SAVE], !app.busy);
    EnableWindow(ui.controls[HOME_AUTO], !app.busy);
    EnableWindow(ui.controls[DELAY], app.draft.adaptive);
    EnableWindow(ui.controls[CRITICAL], app.draft.adaptive);
    EnableWindow(ui.controls[PREV], app.page_offset > 0);
    EnableWindow(ui.controls[NEXT], app.page_offset + PROC_PAGE_ROWS < (UINT)app.processes.count);
    EnableWindow(ui.controls[PRIOR], app.history_offset > 0);
    EnableWindow(ui.controls[LATER], app.history_offset + HISTORY_ROWS < app.history.count);
    EnableWindow(ui.controls[GROUP], !app.guards_only);
    EnableWindow(ui.controls[SORT], !app.guards_only);
    for (UINT i = 0; i < PROC_PAGE_ROWS; ++i) {
        BOOL shown = app.page == PROCESSES && i + app.page_offset < (UINT)app.processes.count;
        HWND control = ui.controls[ROW + i];
        if (!!(GetWindowLongW(control, GWL_STYLE) & WS_VISIBLE) != shown) {
            ShowWindow(control, shown ? SW_SHOWNA : SW_HIDE);
        }
        if (shown) {
            InvalidateRect(control, NULL, FALSE);
        }
    }
    InvalidateRect(app.window, NULL, FALSE);
    for (UINT i = 0; i < ARRAYSIZE(items); ++i) {
        const Control *ctl = &items[i];
        if (is_edit(ctl->id)) {
            continue;
        }
        if (ctl->page == app.page || ctl->page == ALL_PAGES) {
            InvalidateRect(ui.controls[ctl->id], NULL, FALSE);
        }
    }
}

LRESULT ui_edit(HDC dc) {
    SetBkColor(dc, c.field);
    SetTextColor(dc, c.text);
    return (LRESULT)ui.field;
}

static void time_label(WCHAR *text, const SYSTEMTIME *time) {
    wsprintfW(text, L"%02u:%02u:%02u", (UINT)time->wHour, (UINT)time->wMinute, (UINT)time->wSecond);
}

static void gain_text(WCHAR *text, const LogEntry *log) {
    if (log->error) {
        wsprintfW(text, L"失败 0x%08lX", log->error);
    } else if (!log->measured) {
        lstrcpyW(text, L"已完成");
    } else {
        LONG change = (LONG)log->after - (LONG)log->before;
        wsprintfW(text, L"%s%ld MiB", change > 0 ? L"+" : L"", change);
    }
}

static void status_text(WCHAR *text) {
    const Monitor *m = &app.monitor;
    ULONGLONG now = GetTickCount64();
    if (app.busy) {
        lstrcpyW(text, L"正在优化内存…");
    } else if (!app.valid) {
        lstrcpyW(text, L"暂时无法读取内存");
    } else if (!app.settings.enabled) {
        lstrcpyW(text, L"自动优化已关闭");
    } else if (!app.elevated) {
        lstrcpyW(text, L"自动优化等待授权");
    } else if (m->paused) {
        lstrcpyW(text, L"自动优化已暂停");
    } else if (m->fullscreen) {
        lstrcpyW(text, L"全屏保护中");
    } else if (now < m->backoff) {
        lstrcpyW(text, L"收益较低，暂缓自动优化");
    } else if (m->last_job && now - m->last_job < app.settings.cooldown * 60000ULL) {
        wsprintfW(text, L"冷却剩余 %lu 秒",
                  (DWORD)((m->last_job + app.settings.cooldown * 60000ULL - now + 999) / 1000));
    } else if (m->handled) {
        lstrcpyW(text, L"本次高峰已处理");
    } else if (m->critical_since || m->high_since) {
        lstrcpyW(text, L"正在确认内存高峰");
    } else {
        lstrcpyW(text, L"自动优化监测中");
    }
}

static void graph(HDC dc, RECT rect, UINT seconds, BOOL interactive) {
    int width = rect.right - rect.left, height = rect.bottom - rect.top;
    fill(dc, rect, c.card);
    for (int i = 1; i <= 4; ++i) {
        int y = rect.top + (height - 1) * i / 4;
        fill(dc, (RECT){rect.left, y, rect.right, y + 1}, mix(c.card, c.muted, 42));
    }
    if (!app.sample_count) {
        return;
    }
    const UINT newest = (app.tail + CAPACITY - 1) % CAPACITY;
    ULONGLONG end = app.points[newest].tick;
    if (interactive && seconds == 60 && app.settings.motion && !app.in_tray && app.sample_count > 1) {
        ULONGLONG now = GetTickCount64();
        // Let the right edge interpolate between two real observations.
        // The live numeric readout always uses the newest sample.
        if (now >= 1100 && now - end < 2000) {
            end = min(end, now - 1100);
        }
    }
    // Small fixed buffers cover up to 400% scaling, with a one-column
    // envelope for samples that land in the same screen column.
    static POINT points[CAPACITY + 4];
    int n = 0, closest = -1, distance = INT_MAX;
    SamplePoint hovered = {0};
    for (UINT j = 0; j < app.sample_count; ++j) {
        SamplePoint point = app.points[(newest + CAPACITY - j) % CAPACITY];
        if (point.tick > end) {
            if (j + 1 == app.sample_count) {
                break;
            }
            SamplePoint older = app.points[(newest + CAPACITY - j - 1) % CAPACITY];
            if (older.tick > end) {
                continue;
            }
            if (point.tick - older.tick > 12000) {
                end = point.tick;
            } else {
                point.tenths =
                    older.tenths + MulDiv((int)point.tenths - (int)older.tenths, (int)(end - older.tick),
                                          (int)(point.tick - older.tick));
                point.tick = end;
            }
        }
        ULONGLONG age = end - point.tick;
        if (age > seconds * 1000ULL) {
            break;
        }
        int x = rect.right - 1 - (int)(age * (width - 1) / (seconds * 1000ULL));
        int y = rect.bottom - 2 - (int)(point.tenths * (height - 4) / 1000);
        if (n && x == points[n - 1].x) {
            points[n - 1].y = min(points[n - 1].y, y);
        } else {
            points[n++] = (POINT){x, y};
        }
        int d = x > ui.hover ? x - ui.hover : ui.hover - x;
        if (interactive && ui.hover >= rect.left && d < distance) {
            distance = d;
            closest = n - 1;
            hovered = point;
        }
    }
    if (!n) {
        return;
    }
    int saved = SaveDC(dc);
    IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    int first = 0;
    HPEN line = CreatePen(PS_SOLID, max(px(2), 1), c.purple);
    for (int i = 1; i <= n; ++i) {
        if (i < n && points[i - 1].x - points[i].x <= max(3, 12 * width / (int)seconds)) {
            continue;
        }
        int count = i - first;
        if (count >= 2) {
            static POINT path[CAPACITY * 3 + 6];
            int length = 0;
            path[length++] = points[first];
            for (int k = first + 1; k < i; ++k) {
                POINT a = points[k - 1], b = points[k];
                int dx = (a.x - b.x) / 3;
                int left_slope = 0, right_slope = 0;
                if (k > first + 1 && (a.y - points[k - 2].y) * (b.y - a.y) > 0) {
                    left_slope = MulDiv(b.y - points[k - 2].y, dx, points[k - 2].x - b.x);
                }
                if (k + 1 < i && (b.y - a.y) * (points[k + 1].y - b.y) > 0) {
                    right_slope = MulDiv(points[k + 1].y - a.y, dx, a.x - points[k + 1].x);
                }
                int lo = min(a.y, b.y), hi = max(a.y, b.y);
                path[length++] = (POINT){a.x - dx, max(lo, min(hi, a.y + left_slope))};
                path[length++] = (POINT){b.x + dx, max(lo, min(hi, b.y - right_slope))};
                path[length++] = b;
            }
            int clip = SaveDC(dc);
            BeginPath(dc);
            MoveToEx(dc, path[0].x, path[0].y, NULL);
            PolyBezierTo(dc, path + 1, length - 1);
            LineTo(dc, points[i - 1].x, rect.bottom);
            LineTo(dc, points[first].x, rect.bottom);
            CloseFigure(dc);
            EndPath(dc);
            SelectClipPath(dc, RGN_AND);
            for (int stripe = 0; stripe < 24; ++stripe) {
                int y = rect.top + stripe * height / 24;
                fill(dc,
                     (RECT){points[i - 1].x, y, points[first].x + 1, rect.top + (stripe + 1) * height / 24},
                     mix(c.card, c.purple, 80 - 3 * stripe));
            }
            RestoreDC(dc, clip);
            SelectObject(dc, line);
            PolyBezier(dc, path, length);
        }
        first = i;
    }
    RestoreDC(dc, saved);
    DeleteObject(line);
    int half = px(4);
    int x = points[0].x, y = points[0].y;
    card(dc, (RECT){x - half, y - half, x + half, y + half}, 5, c.purple, c.card);
    if (closest >= 0 && distance < px(32)) {
        x = points[closest].x;
        fill(dc, (RECT){x, rect.top, x + 1, rect.bottom}, c.muted);
        WCHAR text[64];
        wsprintfW(text, L"%lu 秒前   %lu.%lu%%", (DWORD)((end - hovered.tick) / 1000), hovered.tenths / 10,
                  hovered.tenths % 10);
        int x1 = max(rect.left, min(rect.right - px(157), x - px(78)));
        RECT tip = {x1, rect.top + px(4), x1 + px(157), rect.top + px(31)};
        card(dc, tip, 6, c.field, c.edge);
        label(dc, tip, text, SMALL, c.text, DT_CENTER);
    }
}

static RECT plot_rect(void) {
    return app.page == HISTORY ? box(45, 114, 684, 112) : box(45, 158, 684, 95);
}

void ui_motion(void) {
    if (app.page != OVERVIEW || app.in_tray || ui.hover >= 0 || !app.sample_count) {
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (now - app.points[(app.tail + CAPACITY - 1) % CAPACITY].tick > 1800) {
        return;
    }
    ULONGLONG column = now * (ULONGLONG)px(684) / 60000;
    if (column == ui.frame && app.settings.motion != 2) {
        return;
    }
    ui.frame = column;
    RECT r = plot_rect();
    InflateRect(&r, px(5), px(5));
    InvalidateRect(app.window, &r, FALSE);
}

void ui_hover(int x, int y) {
    if (app.page != OVERVIEW && app.page != HISTORY) {
        return;
    }
    RECT r = plot_rect();
    int pos = PtInRect(&r, (POINT){x, y}) ? x : -1;
    if (pos == ui.hover) {
        return;
    }
    ui.hover = pos;
    if (pos >= 0) {
        TRACKMOUSEEVENT event = {sizeof(event), TME_LEAVE, app.window, 0};
        TrackMouseEvent(&event);
    }
    InflateRect(&r, px(5), px(5));
    InvalidateRect(app.window, &r, FALSE);
}

static void overview(HDC dc) {
    WCHAR text[180], size[36], total[36];
    card(dc, box(22, 67, 732, 335), 11, c.card, c.edge);
    circle(dc, 44, 90, 9, c.purple);
    left(dc, 62, 80, 140, 28, L"物理内存", MEDIUM, c.text);
    if (app.valid) {
        format_size(size, app.sample.total - app.sample.available);
        format_size(total, app.sample.total);
        wsprintfW(text, L"%s  /  %s", size, total);
    } else {
        lstrcpyW(text, L"内存数据暂不可用");
    }
    right(dc, 420, 79, 308, 28, text, BODY, c.muted);
    wsprintfW(text, L"%u%%", app.percent);
    left(dc, 42, 102, 180, 52, app.valid ? text : L"—", LARGE, c.text);
    right(dc, 403, 120, 324, 24, L"最近 60 秒", SMALL, c.muted);
    graph(dc, plot_rect(), 60, TRUE);
    const WCHAR *names[] = {L"已用", L"可用", L"已缓存", app.has_compressed ? L"已压缩" : L"物理内存总量"};
    ULONGLONG values[] = {app.sample.total - app.sample.available, app.sample.available,
                          app.sample.standby + app.sample.modified,
                          app.has_compressed ? app.compressed : app.sample.total};
    for (int i = 0; i < 4; ++i) {
        int x = 45 + i * 178;
        left(dc, x, 263, 152, 22, names[i], SMALL, c.muted);
        format_size(text, values[i]);
        if (!app.valid || (i == 2 && !app.sample.has_standby)) {
            lstrcpyW(text, L"—");
        }
        left(dc, x, 285, 161, 33, text, VALUE_FONT, c.text);
    }
    RECT bar = box(45, 332, 684, 9);
    if (app.valid && app.sample.has_standby) {
        ULONGLONG parts[] = {values[0] - app.sample.modified, app.sample.modified, app.sample.standby,
                             app.sample.available - app.sample.standby};
        COLORREF colors[] = {c.purple, c.gold, c.hint, mix(c.card, c.muted, 90)};
        const WCHAR *captions[] = {L"使用中", L"已修改", L"备用", L"空闲"};
        ULONGLONG sum = 0;
        int start = bar.left;
        for (int i = 0; i < 4; ++i) {
            sum += parts[i];
            int stop = bar.left + (int)(sum * (bar.right - bar.left) / app.sample.total);
            if (stop > start) {
                fill(dc, (RECT){start, bar.top, stop, bar.bottom}, colors[i]);
            }
            start = stop;
            int x = 45 + i * 178;
            circle(dc, x, 364, 8, colors[i]);
            format_size(size, parts[i]);
            wsprintfW(text, L"%s  %s", captions[i], size);
            left(dc, x + 15, 354, 157, 28, text, SMALL, c.muted);
        }
    } else {
        left(dc, 45, 344, 600, 24, L"系统暂未返回内存组成明细", SMALL, c.muted);
    }

    card(dc, box(22, 414, 373, 133), 11, c.card, c.edge);
    card(dc, box(406, 414, 348, 133), 11, c.card, c.edge);
    left(dc, 43, 427, 180, 28, L"自动优化", MEDIUM, c.text);
    rule_text(text, &app.settings);
    left(dc, 43, 461, 334, 29, text, BODY, c.muted);
    wsprintfW(text, L"%s模式", mode_names[app.settings.mode]);
    right(dc, 200, 504, 173, 27, text, SMALL, c.muted);
    left(dc, 427, 427, 160, 28, L"最近一次优化", MEDIUM, c.text);
    if (app.history.count) {
        LogEntry *entry = &app.history.rows[0];
        gain_text(text, entry);
        right(dc, 546, 427, 188, 28, text, MEDIUM, entry->error ? c.red : c.mint);
        time_label(size, &entry->time);
        wsprintfW(text, L"%s    %s · %s", size, entry->automatic ? L"自动" : L"手动",
                  mode_names[entry->mode]);
    } else {
        lstrcpyW(text, L"暂无优化记录");
    }
    left(dc, 427, 461, 300, 29, text, BODY, c.muted);
}

static void draw_process_page(HDC dc) {
    WCHAR text[128];
    wsprintfW(text, L"%s  %d", app.guards_only ? L"保护名单" : L"内存排行", app.processes.count);
    left(dc, 26, 66, 305, 40, text, TITLE, c.text);
    card(dc, box(22, 118, 732, 388), 10, c.card, c.edge);
    left(dc, 46, 124, 223, 27, L"进程名称", SMALL, c.muted);
    right(dc, 303, 124, 83, 27, L"进程数", SMALL, c.muted);
    right(dc, 405, 124, 147, 27, L"专用工作集", SMALL, c.muted);
    right(dc, 559, 124, 166, 27, app.guards_only ? L"管理" : L"本次变化", SMALL, c.muted);
    fill(dc, box(38, 153, 698, 1), c.edge);
    if (!app.processes.count) {
        left(dc, 48, 200, 660, 35,
             app.guards_only ? L"保护名单为空。双击进程可添加。" : L"暂无可显示的进程。", BODY, c.muted);
    }
    left(dc, 26, 517, 520, 27,
         app.guards_only ? L"点击进程移出名单。仅标准模式按名单跳过进程。"
                         : L"双击查看详情或加入保护名单。连续增长会以橙色标记。",
         SMALL, c.muted);
    wsprintfW(text, L"%u / %u", app.page_offset / PROC_PAGE_ROWS + 1,
              (UINT)max(1, (app.processes.count + PROC_PAGE_ROWS - 1) / PROC_PAGE_ROWS));
    right(dc, 489, 516, 88, 30, text, SMALL, c.text);
}

static void draw_history(HDC dc) {
    WCHAR text[120], num[50];
    card(dc, box(22, 67, 732, 181), 10, c.card, c.edge);
    left(dc, 44, 75, 344, 30, L"内存使用率", MEDIUM, c.text);
    graph(dc, plot_rect(), app.range * 60, TRUE);
    card(dc, box(22, 260, 732, 246), 10, c.card, c.edge);
    left(dc, 43, 269, 250, 28, L"优化记录", MEDIUM, c.text);
    right(dc, 474, 269, 254, 28, L"可用内存变化", SMALL, c.muted);
    if (!app.history.count) {
        left(dc, 43, 350, 630, 35, L"暂无记录。完成优化后会在此显示结果。", BODY, c.muted);
    }
    for (UINT i = 0; i < HISTORY_ROWS && i + app.history_offset < app.history.count; ++i) {
        LogEntry *r = &app.history.rows[i + app.history_offset];
        int y = 303 + i * 32;
        time_label(num, &r->time);
        wsprintfW(text, L"%02u/%02u  %s", (UINT)r->time.wMonth, (UINT)r->time.wDay, num);
        left(dc, 44, y, 163, 30, text, SMALL, c.text);
        wsprintfW(text, L"%s · %s", r->automatic ? L"自动" : L"手动", mode_names[r->mode]);
        left(dc, 210, y, 125, 30, text, BODY, c.muted);
        if (r->measured) {
            wsprintfW(text, L"%lu → %lu MiB", r->before, r->after);
            right(dc, 322, y, 203, 30, text, SMALL, c.muted);
        }
        gain_text(text, r);
        right(dc, 540, y, 189, 30, text, MEDIUM, r->error ? c.red : c.mint);
    }
    wsprintfW(text, L"本次运行的曲线  ·  已保存 %u / %u 条优化记录", app.history.count, LOG_SIZE);
    left(dc, 26, 516, 535, 30, text, SMALL, c.muted);
}

static void draw_settings(HDC dc) {
    card(dc, box(22, 67, 732, 287), 10, c.card, c.edge);
    left(dc, 43, 79, 236, 32, L"自动优化", TITLE, c.text);
    right(dc, 316, 79, 345, 32, L"达到阈值后在后台静默执行", SMALL, c.muted);
    left(dc, 43, 136, 126, 36, L"常规优化", MEDIUM, c.text);
    left(dc, 556, 136, 74, 36, L"持续", BODY, c.muted);
    left(dc, 702, 136, 30, 36, L"秒", BODY, c.muted);
    left(dc, 43, 176, 658, 23, L"轻度清理低优先级缓存。标准模式还会缩减未受保护的后台进程工作集。", SMALL,
         c.muted);
    fill(dc, box(42, 204, 688, 1), c.edge);
    left(dc, 43, 211, 123, 35, L"分级深度优化", MEDIUM, c.text);
    left(dc, 310, 211, 138, 35, L"使用率 (%)", BODY, c.muted);
    left(dc, 556, 211, 75, 35, L"持续", BODY, c.muted);
    left(dc, 702, 211, 30, 35, L"秒", BODY, c.muted);
    left(dc, 43, 250, 687, 24, L"深度模式作用于全系统，包含保护名单中的进程。清理后部分程序可能短暂变慢。",
         SMALL, c.muted);
    fill(dc, box(42, 282, 688, 1), c.edge);
    left(dc, 43, 290, 137, 36, L"冷却时间", MEDIUM, c.text);
    left(dc, 261, 290, 75, 36, L"分钟", BODY, c.muted);
    right(dc, 350, 290, 307, 36, L"全屏时暂停自动优化", BODY, c.text);
    card(dc, box(22, 368, 732, 111), 10, c.card, c.edge);
    left(dc, 43, 382, 92, 36, L"外观主题", MEDIUM, c.text);
    left(dc, 304, 382, 79, 36, L"曲线动画", BODY, c.text);
    right(dc, 518, 382, 143, 36, L"登录时启动", BODY, c.text);
    left(dc, 43, 433, 685, 27, L"登录后可在托盘中启动。自动优化每次启动需授权，最小化后会停止绘制曲线。",
         SMALL, c.muted);
    left(dc, 24, 501, 547, 40, L"自动优化连续两次增加不足 64 MiB 时，将暂缓 30 分钟。", SMALL, c.muted);
    for (UINT i = 0; i < ARRAYSIZE(items); ++i) {
        const Control *ctl = &items[i];
        if (is_edit(ctl->id)) {
            RECT r = box(ctl->x - 4, ctl->y - 4, ctl->w + 8, ctl->h + 8);
            card(dc, r, 5, c.field, GetFocus() == ui.controls[ctl->id] ? c.accent : c.edge);
        }
    }
}

static void paint_all(HDC dc) {
    fill(dc, box(0, 0, UI_WIDTH, UI_HEIGHT), c.base);
    if (app.page == OVERVIEW) {
        overview(dc);
    } else if (app.page == PROCESSES) {
        draw_process_page(dc);
    } else if (app.page == HISTORY) {
        draw_history(dc);
    } else {
        draw_settings(dc);
    }
    fill(dc, box(0, 562, UI_WIDTH, 1), c.edge);
    WCHAR text[128];
    status_text(text);
    circle(dc, 26, 580, 8, app.settings.enabled && app.elevated && !app.monitor.paused ? c.mint : c.muted);
    left(dc, 44, 567, 553, 33, app.feedback[0] ? app.feedback : text, SMALL,
         app.feedback[0] ? c.accent : c.muted);
    wsprintfW(text, L"%lu 秒刷新   ·   %s", (DWORD)max(1u, app.interval / 1000),
              app.elevated ? L"管理员" : L"标准权限");
    right(dc, 585, 567, 165, 33, text, SMALL, c.muted);
}

void ui_paint(HWND window, HDC provided) {
    PAINTSTRUCT paint;
    HDC dc = provided ? provided : BeginPaint(window, &paint);
    RECT area;
    GetClientRect(window, &area);
    RECT update = provided ? area : paint.rcPaint;
    if (area.right > 0 && area.bottom > 0) {
        if (!ui.back) {
            ui.back = CreateCompatibleDC(dc);
            ui.surface = CreateCompatibleBitmap(dc, area.right, area.bottom);
            if (ui.back && ui.surface) {
                ui.original = SelectObject(ui.back, ui.surface);
            } else {
                if (ui.back) {
                    DeleteDC(ui.back);
                }
                if (ui.surface) {
                    DeleteObject(ui.surface);
                }
                ui.back = NULL;
            }
        }
        HDC target = ui.back ? ui.back : dc;
        RECT plot = plot_rect();
        InflateRect(&plot, px(5), px(5));
        if (ui.back && app.page == OVERVIEW && EqualRect(&plot, &update)) {
            fill(target, plot, c.card);
            graph(target, plot_rect(), 60, TRUE);
        } else {
            paint_all(target);
        }
        if (ui.back) {
            BitBlt(dc, update.left, update.top, update.right - update.left, update.bottom - update.top,
                   ui.back, update.left, update.top, SRCCOPY);
        }
    }
    if (!provided) {
        EndPaint(window, &paint);
    }
}

static HICON row_icon(int i, const ProcessRow *row) {
    if (ui.pids[i] == row->pid && ui.births[i] == row->creation) {
        return ui.icons[i];
    }
    if (ui.icons[i]) {
        DestroyIcon(ui.icons[i]);
    }
    ui.icons[i] = NULL;
    ui.pids[i] = row->pid;
    ui.births[i] = row->creation;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row->pid);
    if (process) {
        WCHAR path[1024];
        DWORD length = ARRAYSIZE(path);
        if (QueryFullProcessImageNameW(process, 0, path, &length) && path[1] == L':' && path[2] == L'\\') {
            WCHAR root[] = {path[0], L':', L'\\', 0};
            if (GetDriveTypeW(root) == DRIVE_FIXED) {
                ExtractIconExW(path, 0, NULL, &ui.icons[i], 1);
            }
        }
        CloseHandle(process);
    }
    return ui.icons[i];
}

static void process_row(HDC dc, RECT r, UINT index, BOOL selected) {
    fill(dc, r, selected ? c.field : c.card);
    if (app.page_offset + index >= (UINT)app.processes.count) {
        return;
    }
    ProcessRow *row = &app.processes.rows[app.page_offset + index];
    WCHAR text[80], amount[40];
    HICON icon = app.guards_only ? NULL : row_icon(index, row);
    if (icon) {
        DrawIconEx(dc, px(17), px(10), icon, px(18), px(18), 0, NULL, DI_NORMAL);
    } else {
        circle(dc, 20, 13, 12, c.purple);
    }
    left(dc, 46, 1, 215, 34, row->name, BODY, c.text);
    if (app.guards_only) {
        right(dc, 484, 1, 214, 34, L"移出保护名单", BODY, c.accent);
        return;
    }
    wsprintfW(text, L"%lu", row->count);
    right(dc, 274, 1, 86, 34, text, BODY, c.muted);
    format_size(amount, row->private_bytes);
    right(dc, 375, 1, 151, 34, amount, MEDIUM, c.text);
    if (app.valid) {
        int width = (int)min(150ULL, row->private_bytes * 450 / app.sample.total);
        if (width) {
            fill(dc, box(526 - width, 33, width, 2), c.purple);
        }
    }
    if (protected_name(&app.protection, row->name)) {
        lstrcpyW(text, L"已保护");
    } else if (!row->comparable || (row->delta > -(LONGLONG)MIB && row->delta < (LONGLONG)MIB)) {
        lstrcpyW(text, L"—");
    } else {
        format_size(amount, (ULONGLONG)(row->delta < 0 ? -row->delta : row->delta));
        wsprintfW(text, L"%s%s%s", row->rising >= 3 ? L"连续增长  " : L"", row->delta > 0 ? L"+" : L"−",
                  amount);
    }
    right(dc, 533, 1, 166, 34, text, SMALL, row->rising >= 3 ? c.gold : c.muted);
}

void ui_draw(const DRAWITEMSTRUCT *item) {
    UINT id = item->CtlID;
    HDC dc = item->hDC;
    RECT r = item->rcItem;
    BOOL pressed = (item->itemState & ODS_SELECTED) != 0;
    BOOL disabled = (item->itemState & ODS_DISABLED) != 0;
    BOOL focus = (item->itemState & ODS_FOCUS) != 0 && !(item->itemState & ODS_NOFOCUSRECT);
    if (id >= ROW && id < ROW + PROC_PAGE_ROWS) {
        process_row(dc, r, id - ROW, pressed || focus);
        return;
    }
    WCHAR name[80];
    GetWindowTextW(item->hwndItem, name, ARRAYSIZE(name));
    BOOL primary = id == CLEAN || id == SAVE;
    BOOL tab = id >= TAB && id < TAB + 4;
    BOOL active = tab && id - TAB == app.page;
    BOOL link = id == EDIT_RULE || id == RECORDS;
    BOOL toggle = id == AUTO || id == FULLSCREEN || id == AUTOSTART || id == ADAPTIVE || id == HOME_AUTO;
    BOOL on = FALSE;
    BOOL on_page = primary || tab || id == PREV || id == NEXT || id == PRIOR || id == LATER ||
                   id == GROUP || id == SORT || id == GUARDS;
    COLORREF bg = on_page ? c.base : c.card;
    fill(dc, r, bg);
    switch (id) {
    case CLEAN:
        if (app.busy) {
            lstrcpyW(name, L"优化中…");
        }
        break;
    case GROUP:
        on = app.grouped;
        break;
    case GUARDS:
        on = app.guards_only;
        break;
    case SORT:
        lstrcpyW(name, app.ascending ? L"内存  ↑  从低到高" : L"内存  ↓  从高到低");
        break;
    case RANGE:
        wsprintfW(name, L"最近 %u 分钟  ›", app.range);
        break;
    case MODE:
        wsprintfW(name, L"%s   ▾", mode_names[app.draft.mode]);
        break;
    case THEME:
        wsprintfW(name, L"%s   ▾", theme_names[app.draft.theme]);
        break;
    case UNIT:
        lstrcpyW(name, app.draft.unit ? L"已用 GiB  ⇄" : L"使用率 %  ⇄");
        break;
    case ANIMATION:
        wsprintfW(name, L"%s   ▾", motion_names[app.draft.motion]);
        break;
    case HOME_AUTO:
        on = app.settings.enabled && !app.monitor.paused;
        break;
    case AUTO:
        on = app.draft.enabled;
        break;
    case FULLSCREEN:
        on = app.draft.game;
        break;
    case ADAPTIVE:
        on = app.draft.adaptive;
        break;
    case AUTOSTART:
        on = app.draft_startup;
        break;
    }
    if (toggle) {
        RECT track = r;
        track.top += px(1);
        track.bottom -= px(1);
        card(dc, track, 12, on ? c.accent : c.field, on ? c.accent : c.muted);
        int d = track.bottom - track.top - px(8);
        int x = on ? track.right - px(4) - d : track.left + px(4);
        int y = track.top + px(4);
        COLORREF dot = on ? (app.dark ? c.base : RGB(255, 255, 255)) : c.muted;
        card(dc, (RECT){x, y, x + d, y + d}, 10, dot, dot);
    } else if (tab || link) {
        if (active) {
            RECT line = {r.right / 2 - px(15), r.bottom - px(4), r.right / 2 + px(15), r.bottom - px(1)};
            card(dc, line, 2, c.accent, c.accent);
        }
        label(dc, r, name, tab ? MEDIUM : BODY, link ? c.accent : (active ? c.text : c.muted), DT_CENTER);
    } else {
        COLORREF fill_color = primary ? c.accent : on ? mix(c.field, c.accent, 40) : c.field;
        if (pressed) {
            fill_color = mix(fill_color, c.text, 30);
        }
        if (disabled) {
            fill_color = c.field;
        }
        card(dc, r, 6, fill_color, primary && !disabled ? fill_color : on ? c.accent : c.edge);
        COLORREF ink = primary ? (app.dark ? c.base : RGB(255, 255, 255)) : on ? c.accent : c.text;
        label(dc, r, name, primary ? MEDIUM : BODY, disabled ? c.muted : ink, DT_CENTER);
    }
    if (focus) {
        InflateRect(&r, -px(3), -px(3));
        DrawFocusRect(dc, &r);
    }
}

void ui_tray_panel(HDC dc, RECT r) {
    fill(dc, r, c.card);
    WCHAR text[128], amount[32];
    wsprintfW(text, L"内存使用率   %u%%", app.percent);
    left(dc, 18, 10, 268, 28, text, MEDIUM, c.text);
    graph(dc, box(18, 44, 264, 47), 60, FALSE);
    format_size(amount, app.sample.available);
    wsprintfW(text, L"可用 %s", amount);
    left(dc, 18, 99, 146, 25, text, BODY, c.text);
    if (app.sample.has_standby) {
        format_size(amount, app.sample.standby + app.sample.modified);
        wsprintfW(text, L"缓存 %s", amount);
        right(dc, 151, 99, 132, 25, text, SMALL, c.muted);
    }
    status_text(text);
    left(dc, 18, 128, 261, 26, text, SMALL, c.accent);
}

HICON ui_icon(UINT percent) {
    int size = max(GetSystemMetrics(SM_CXSMICON), 16);
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) {
        return NULL;
    }
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    DWORD *pixels = NULL;
    HBITMAP color = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    HICON icon = NULL;
    if (color && mask && pixels) {
        HGDIOBJ original = SelectObject(dc, color);
        RECT r = {0, 0, size, size};
        COLORREF bg = percent >= 95   ? RGB(255, 126, 126)
                      : percent >= 85 ? RGB(255, 169, 70)
                      : percent >= 70 ? RGB(255, 215, 87)
                                      : RGB(103, 223, 184);
        fill(dc, r, bg);
        WCHAR value[8];
        wsprintfW(value, L"%u", percent);
        HFONT font = CreateFontW(-(size * (percent == 100 ? 64 : 84) / 100), 0, 0, 0, FW_BOLD, FALSE, FALSE,
                                 FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ previous = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(15, 28, 37));
        DrawTextW(dc, value, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        GdiFlush();
        for (int i = 0; i < size * size; ++i) {
            pixels[i] |= 0xff000000;
        }
        SelectObject(dc, previous);
        DeleteObject(font);
        SelectObject(dc, original);
        ICONINFO info = {TRUE, 0, 0, mask, color};
        icon = CreateIconIndirect(&info);
    }
    if (color) {
        DeleteObject(color);
    }
    if (mask) {
        DeleteObject(mask);
    }
    DeleteDC(dc);
    return icon;
}
