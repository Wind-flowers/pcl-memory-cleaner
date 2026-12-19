#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include "ui.h"

#define MAIN_CLASS L"PclMemoryCleanupWindow"
#define APP_TITLE L"内存优化"
#define SETTINGS_KEY L"Software\\PclMemoryCleanup"
#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_NAME L"MemoryCleanup"
#define MUTEX_NAME L"Local\\PclMemoryCleanup.8D639925"
#define FLYOUT_CLASS L"MemoryCleanupTrayPanel"

#define TRAY_EVENT (WM_APP + 1)
#define JOB_DONE (WM_APP + 2)
#define RESTORE_WINDOW (WM_APP + 3)
#define REQUEST_AUTH (WM_APP + 4)

App app;

static void refresh_processes(void);

static struct {
    BOOL added, v4, menu, defer_samples, preview;
    UINT percent, recreated;
    HICON icon;
    HANDLE worker;
    CleanupResult result;
    BOOL automatic;
    UINT job_mode;
    Protection protection;
    ULONGLONG last_table, last_sample, last_compression;
} runtime;

static BOOL read_value(const WCHAR *key, void *data, DWORD bytes) {
    if (runtime.preview) {
        return FALSE;
    }
    DWORD size = bytes;
    LSTATUS status =
        RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, key, RRF_RT_REG_BINARY, NULL, data, &size);
    return status == ERROR_SUCCESS && size == bytes;
}

static BOOL put_value(const WCHAR *key, const void *data, DWORD bytes) {
    if (runtime.preview) {
        return FALSE;
    }
    return RegSetKeyValueW(HKEY_CURRENT_USER, SETTINGS_KEY, key, REG_BINARY, data, bytes) == ERROR_SUCCESS;
}

static BOOL startup_option(BOOL write, BOOL enabled) {
    if (runtime.preview) {
        return FALSE;
    }
    WCHAR path[512], command[540], current[540];
    DWORD size = sizeof(current);
    DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) {
        return FALSE;
    }
    wsprintfW(command, L"\"%s\" --tray", path);
    if (!write) {
        LSTATUS status =
            RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME, RRF_RT_REG_SZ, NULL, current, &size);
        return status == ERROR_SUCCESS && !lstrcmpiW(command, current);
    }
    if (enabled) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME, REG_SZ, command,
                               (lstrlenW(command) + 1) * sizeof(WCHAR)) == ERROR_SUCCESS;
    }
    LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
}

static void load_data(void) {
    Settings defaults = {
        .threshold = 85,
        .seconds = 15,
        .critical = 95,
        .delay = 5,
        .cooldown = 5,
        .mode = STANDARD,
        .game = TRUE,
        .motion = 1,
        .adaptive = TRUE,
    };
    if (!read_value(L"SettingsV3", &app.settings, sizeof(app.settings)) || !valid_rule(&app.settings)) {
        // The legacy value contains only enabled, unit and threshold.
        Settings old = defaults;
        if (read_value(L"SettingsV1", &old, sizeof(DWORD) * 3) && valid_rule(&old)) {
            defaults = old;
            if (!old.unit && old.threshold >= old.critical) {
                defaults.adaptive = 0;
            }
        }
        app.settings = defaults;
    }
    app.startup = startup_option(FALSE, FALSE);
    if (!read_value(L"HistoryV3", &app.history, sizeof(app.history)) || app.history.count > LOG_SIZE) {
        app.history.count = 0;
    }
    for (UINT i = 0; i < app.history.count; ++i) {
        if (app.history.rows[i].mode > DEEP) {
            app.history.count = 0;
            break;
        }
    }
    if (!read_value(L"ProtectedV3", &app.protection, sizeof(app.protection))) {
        ZeroMemory(&app.protection, sizeof(app.protection));
    }
    for (int i = 0; i < MAX_PROTECTED; ++i) {
        app.protection.names[i][NAME_CHARS - 1] = 0;
    }
    app.grouped = TRUE;
    app.range = 5;
    app.draft = app.settings;
    app.draft_startup = app.startup;
}

static void notice(const WCHAR *text) {
    lstrcpynW(app.feedback, text, ARRAYSIZE(app.feedback));
    SetTimer(app.window, FEEDBACK_TIMER, 6500, NULL);
    ui_refresh();
}

static void reset_rule(void) {
    app.monitor.paused = FALSE;
    app.monitor.handled = 0;
    app.monitor.high_since = app.monitor.critical_since = 0;
    app.monitor.fullscreen = FALSE;
}

static BOOL save_settings(Settings changes) {
    if (!put_value(L"SettingsV3", &changes, sizeof(changes))) {
        notice(L"无法写入当前用户的设置。");
        return FALSE;
    }
    BOOL changed = app.settings.theme != changes.theme;
    if (app.settings.enabled != changes.enabled || app.settings.threshold != changes.threshold ||
        app.settings.unit != changes.unit || app.settings.adaptive != changes.adaptive ||
        app.settings.critical != changes.critical) {
        reset_rule();
    }
    app.settings = app.draft = changes;
    if (changed) {
        ui_theme();
    }
    ui_reload();
    return TRUE;
}

static void hide_panel(void) {
    KillTimer(app.window, HOVER_TIMER);
    if (app.flyout) {
        ShowWindow(app.flyout, SW_HIDE);
    }
}

static void update_tray(DWORD action) {
    NOTIFYICONDATAW data = {0};
    data.cbSize = sizeof(data);
    data.hWnd = app.window;
    data.uID = 1;
    if (action == NIM_DELETE) {
        Shell_NotifyIconW(NIM_DELETE, &data);
        runtime.added = FALSE;
        return;
    }
    data.uFlags = NIF_TIP | NIF_ICON | NIF_MESSAGE;
    if (!runtime.v4) {
        data.uFlags |= NIF_SHOWTIP;
    }
    data.uCallbackMessage = TRAY_EVENT;
    HICON icon = ui_icon(app.percent);
    data.hIcon = icon ? icon : runtime.icon;
    wsprintfW(data.szTip, L"内存使用率 %u%%", app.percent);
    runtime.added = Shell_NotifyIconW(action, &data);
    if (icon) {
        DestroyIcon(icon);
    }
    if (runtime.added && action == NIM_ADD) {
        data.uVersion = NOTIFYICON_VERSION_4;
        runtime.v4 = Shell_NotifyIconW(NIM_SETVERSION, &data);
        if (runtime.v4) {
            data.uFlags = NIF_TIP;
            Shell_NotifyIconW(NIM_MODIFY, &data);
        }
    }
    runtime.percent = app.percent;
}

static void show_panel(void) {
    if (runtime.menu || !app.flyout) {
        return;
    }
    RECT icon;
    NOTIFYICONIDENTIFIER id = {0};
    id.cbSize = sizeof(id);
    id.hWnd = app.window;
    id.uID = 1;
    POINT pt;
    GetCursorPos(&pt);
    if (FAILED(Shell_NotifyIconGetRect(&id, &icon))) {
        icon = (RECT){pt.x - 8, pt.y - 8, pt.x + 8, pt.y + 8};
    }
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &monitor);
    int w = MulDiv(300, app.dpi, 96), h = MulDiv(164, app.dpi, 96);
    int x = max(monitor.rcWork.left + 6, min(pt.x - w / 2, monitor.rcWork.right - w - 6));
    int y = icon.top - h - 8;
    if (y < monitor.rcWork.top) {
        y = icon.bottom + 8;
    }
    SetWindowPos(app.flyout, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(app.flyout, NULL, FALSE);
    SetTimer(app.window, HOVER_TIMER, 4500, NULL);
}

static void show_window(void) {
    hide_panel();
    app.in_tray = FALSE;
    app.interval = 1000;
    ShowWindow(app.window, IsIconic(app.window) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(app.window);
    if (app.page == PROCESSES) {
        refresh_processes();
    }
    ui_refresh();
    SetTimer(app.window, SAMPLE_TIMER, 1000, NULL);
}

static BOOL minimize_to_tray(void) {
    if (!runtime.added) {
        update_tray(NIM_ADD);
    }
    if (!runtime.added) {
        return FALSE;
    }
    app.in_tray = TRUE;
    ShowWindow(app.window, SW_HIDE);
    ui_release_cache();
    ui_clear_icons();
    return TRUE;
}

static void authorize(BOOL manual) {
    if (app.busy || app.authorizing || runtime.preview) {
        return;
    }
    static WCHAR path[32768];
    DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!length || length == ARRAYSIZE(path)) {
        notice(L"无法获取当前程序路径。");
        return;
    }
    WCHAR args[100];
    wsprintfW(args, L"--resume %lu %u %u %u", GetCurrentProcessId(), manual ? 1u : 0u,
              app.in_tray ? 1u : 0u, app.page);
    SHELLEXECUTEINFOW launch = {0};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    launch.lpVerb = L"runas";
    launch.lpFile = path;
    launch.lpParameters = args;
    launch.nShow = SW_SHOWNORMAL;
    app.authorizing = TRUE;
    hide_panel();
    if (ShellExecuteExW(&launch)) {
        DestroyWindow(app.window);
        return;
    }
    app.authorizing = FALSE;
    notice(L"未取得管理员权限。再次点击优化或应用设置可重新授权。");
}

static DWORD WINAPI perform_cleanup(void *unused) {
    (void)unused;
    clean_memory(&runtime.result, runtime.job_mode, &runtime.protection);
    PostMessageW(app.window, JOB_DONE, 0, 0);
    return 0;
}

static void begin_cleanup(UINT mode, BOOL automatic) {
    if (runtime.preview || app.busy || app.authorizing) {
        return;
    }
    if (!app.elevated) {
        if (!automatic) {
            authorize(TRUE);
        }
        return;
    }
    runtime.automatic = automatic;
    runtime.job_mode = mode;
    runtime.protection = app.protection;
    runtime.worker = CreateThread(NULL, 0, perform_cleanup, NULL, 0, NULL);
    if (!runtime.worker) {
        app.monitor.backoff = GetTickCount64() + 60000;
        notice(L"无法启动清理任务。");
        return;
    }
    app.busy = TRUE;
    if (automatic) {
        app.monitor.handled = mode == DEEP ? 2 : 1;
    }
    app.feedback[0] = 0;
    ui_refresh();
}

static void finish_cleanup(void) {
    if (!runtime.worker) {
        return;
    }
    WaitForSingleObject(runtime.worker, INFINITE);
    CloseHandle(runtime.worker);
    runtime.worker = NULL;
    app.busy = FALSE;
    CleanupResult *result = &runtime.result;
    if (app.history.count < LOG_SIZE) {
        ++app.history.count;
    }
    for (UINT i = app.history.count - 1; i; --i) {
        app.history.rows[i] = app.history.rows[i - 1];
    }
    LogEntry *log = &app.history.rows[0];
    GetLocalTime(&log->time);
    log->mode = runtime.job_mode;
    log->automatic = runtime.automatic;
    log->error = result->error ? result->error : (result->status < 0 ? (DWORD)result->status : 0);
    log->measured = result->measured_before && result->measured_after;
    log->before = (DWORD)(result->before.available / MIB);
    log->after = (DWORD)(result->after.available / MIB);
    policy_finished(&app.monitor, GetTickCount64(), !log->error && log->measured,
                    (LONG)log->after - (LONG)log->before, runtime.automatic);
    if (!put_value(L"HistoryV3", &app.history, sizeof(app.history))) {
        notice(L"本次优化记录仅保留在当前会话。");
    }
    ui_refresh();
}

static BOOL fullscreen_app(void) {
    HWND window = GetForegroundWindow();
    if (!window || window == app.window || window == GetDesktopWindow() || window == GetShellWindow()) {
        return FALSE;
    }
    WCHAR name[64];
    GetClassNameW(window, name, ARRAYSIZE(name));
    if (!lstrcmpW(name, L"WorkerW") || !lstrcmpW(name, L"Progman") || IsIconic(window)) {
        return FALSE;
    }
    RECT rect;
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    if (!GetClientRect(window, &rect) ||
        !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return FALSE;
    }
    MapWindowPoints(window, NULL, (POINT *)&rect, 2);
    RECT screen = monitor.rcMonitor;
    return rect.left <= screen.left && rect.top <= screen.top && rect.right >= screen.right &&
           rect.bottom >= screen.bottom;
}

static void refresh_processes(void) {
    runtime.last_table = GetTickCount64();
    if (app.guards_only) {
        app.processes.count = 0;
        for (int i = 0; i < MAX_PROTECTED; ++i) {
            if (!app.protection.names[i][0]) {
                continue;
            }
            ProcessRow *item = &app.processes.rows[app.processes.count++];
            ZeroMemory(item, sizeof(*item));
            lstrcpyW(item->name, app.protection.names[i]);
        }
    } else if (!list_memory(&app.processes, app.grouped, app.ascending)) {
        notice(L"无法读取进程列表。");
        return;
    }
    if (app.processes.has_compressed) {
        app.compressed = app.processes.compressed;
        app.has_compressed = TRUE;
    }
    if (app.page_offset >= (UINT)app.processes.count) {
        app.page_offset = 0;
    }
    ui_refresh();
}

static void sample_now(void) {
    ULONGLONG now = GetTickCount64();
    app.valid = sample_memory(&app.sample) && app.sample.total && app.sample.total >= app.sample.available;
    if (app.valid) {
        ULONGLONG used = app.sample.total - app.sample.available;
        UINT tenths = (UINT)((used * 1000 + app.sample.total / 2) / app.sample.total);
        app.percent = (tenths + 5) / 10;
        if (!app.sample_count || now - runtime.last_sample >= 750) {
            app.points[app.tail] = (SamplePoint){now, tenths};
            runtime.last_sample = now;
            app.tail = (app.tail + 1) % CAPACITY;
            if (app.sample_count < CAPACITY) {
                ++app.sample_count;
            }
        }
        if (app.elevated && !app.busy && !app.authorizing && !runtime.defer_samples) {
            int mode = evaluate(&app.monitor, &app.settings, now, used, app.sample.total,
                                app.settings.enabled && app.settings.game && fullscreen_app());
            if (mode >= 0) {
                begin_cleanup((UINT)mode, TRUE);
            }
        }
        if (!app.in_tray && app.page == PROCESSES && now - runtime.last_table >= 3000) {
            refresh_processes();
        }
    } else {
        app.monitor.high_since = app.monitor.critical_since = 0;
    }
    if (!runtime.added) {
        update_tray(NIM_ADD);
    } else if (runtime.percent != app.percent) {
        update_tray(NIM_MODIFY);
    }
    if (!app.in_tray && app.page == OVERVIEW &&
        (!runtime.last_compression || now - runtime.last_compression >= 5000)) {
        app.has_compressed = compressed_memory(&app.compressed);
        runtime.last_compression = now;
    }
    if (IsWindowVisible(app.flyout)) {
        InvalidateRect(app.flyout, NULL, FALSE);
    }
    BOOL quick =
        !app.in_tray || (app.settings.enabled && !app.monitor.paused &&
                         (app.monitor.critical_since || app.monitor.high_since || app.percent >= 80));
    UINT interval = quick ? 1000 : (app.settings.enabled ? 3000 : 5000);
    if (interval != app.interval) {
        app.interval = interval;
        SetTimer(app.window, SAMPLE_TIMER, app.interval, NULL);
    }
    if (app.page == OVERVIEW || app.page == HISTORY || app.busy) {
        ui_refresh();
    } else if (!app.in_tray) {
        RECT footer;
        GetClientRect(app.window, &footer);
        footer.top = MulDiv(563, app.dpi, 96);
        InvalidateRect(app.window, &footer, FALSE);
    }
}

static void set_page(UINT page) {
    if (page > SETTINGS) {
        return;
    }
    if (app.page == PROCESSES && page != PROCESSES) {
        ui_clear_icons();
    }
    app.page = page;
    app.feedback[0] = 0;
    if (page == PROCESSES) {
        app.processes.count = 0;
        refresh_processes();
    }
    if (page == SETTINGS) {
        app.draft = app.settings;
        app.draft_startup = app.startup;
    }
    ui_reload();
}

static BOOL numeric(UINT id, BOOL decimal, DWORD *value) {
    WCHAR text[32];
    GetDlgItemTextW(app.window, id, text, ARRAYSIZE(text));
    return parse_threshold(text, decimal, value);
}

static void save_draft(void) {
    Settings s = app.draft;
    if (!numeric(VALUE, s.unit, &s.threshold) || !s.threshold || (!s.unit && s.threshold > 100) ||
        (s.unit && app.valid && GIB * s.threshold > 10 * app.sample.total)) {
        notice(s.unit ? L"请输入有效容量，最多一位小数，且不能超过物理内存总量。"
                      : L"使用率应为 1 到 100 的整数。");
        return;
    }
    if (!numeric(SECONDS, FALSE, &s.seconds) || s.seconds > 600 ||
        (s.adaptive && (!numeric(DELAY, FALSE, &s.delay) || s.delay > 600))) {
        notice(L"持续时间应为 0 到 600 秒。");
        return;
    }
    if (!numeric(COOLDOWN, FALSE, &s.cooldown) || s.cooldown < 1 || s.cooldown > 120) {
        notice(L"冷却时间应为 1 到 120 分钟。");
        return;
    }
    if (s.adaptive && (!numeric(CRITICAL, FALSE, &s.critical) || !s.critical || s.critical > 100 ||
                       (!s.unit && s.critical <= s.threshold) ||
                       (s.unit && app.valid && s.critical * app.sample.total <= s.threshold * GIB * 10))) {
        notice(L"深度优化阈值须高于常规阈值且不超过 100%，也可关闭分级优化。");
        return;
    }
    if (!valid_rule(&s)) {
        notice(L"请检查设置中的数值。");
        return;
    }
    BOOL startup = app.draft_startup;
    if (!save_settings(s)) {
        return;
    }
    app.monitor.paused = FALSE;
    BOOL saved = startup == app.startup || startup_option(TRUE, startup);
    if (saved) {
        app.startup = startup;
    }
    app.draft_startup = app.startup;
    notice(saved ? L"已保存设置" : L"已保存内存规则，但登录启动设置失败。");
    if (s.enabled && !app.elevated) {
        authorize(FALSE);
    }
}

static UINT menu_at(HMENU menu, HWND control) {
    POINT pt;
    if (control) {
        RECT r;
        GetWindowRect(control, &r);
        pt = (POINT){r.left, r.bottom};
    } else {
        GetCursorPos(&pt);
    }
    runtime.menu = TRUE;
    SetForegroundWindow(app.window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0,
                                  app.window, NULL);
    runtime.menu = FALSE;
    PostMessageW(app.window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    return command;
}

static void tray_menu(void) {
    if (runtime.menu || app.authorizing) {
        return;
    }
    hide_panel();
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    AppendMenuW(menu, MF_STRING, 1, L"打开内存优化");
    AppendMenuW(menu, app.busy ? MF_GRAYED : MF_STRING, 2, app.busy ? L"正在优化…" : L"立即优化");
    HMENU modes = CreatePopupMenu();
    for (int i = 0; i < 3; ++i) {
        AppendMenuW(modes, (UINT)i == app.settings.mode ? MF_CHECKED : MF_STRING, i + 10, mode_names[i]);
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)modes, L"优化模式");
    AppendMenuW(menu, app.settings.enabled ? MF_STRING : MF_GRAYED, 3,
                app.monitor.paused ? L"继续自动优化" : L"暂停自动优化");
    AppendMenuW(menu, MF_STRING, 4, L"设置");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 5, L"退出");
    SetMenuDefaultItem(menu, 1, FALSE);
    UINT action = menu_at(menu, NULL);
    switch (action) {
    case 1:
        show_window();
        break;
    case 2:
        begin_cleanup(app.settings.mode, FALSE);
        break;
    case 3:
        app.monitor.paused = !app.monitor.paused;
        app.monitor.high_since = app.monitor.critical_since = 0;
        if (!app.monitor.paused && !app.elevated) {
            authorize(FALSE);
        } else {
            ui_refresh();
        }
        break;
    case 4:
        set_page(SETTINGS);
        show_window();
        break;
    case 5:
        PostMessageW(app.window, WM_CLOSE, 0, 0);
        break;
    case 10:
    case 11:
    case 12: {
        Settings changed = app.settings;
        changed.mode = action - 10;
        save_settings(changed);
        break;
    }
    }
}

static void toggle_protection(const WCHAR *name) {
    int slot = -1;
    for (int i = 0; i < MAX_PROTECTED; ++i) {
        if (!lstrcmpiW(app.protection.names[i], name)) {
            slot = i;
            break;
        }
        if (!app.protection.names[i][0] && slot == -1) {
            slot = i;
        }
    }
    if (slot < 0) {
        notice(L"保护名单已满，请先移除一项。");
        return;
    }
    Protection changes = app.protection;
    if (changes.names[slot][0]) {
        changes.names[slot][0] = 0;
    } else {
        lstrcpyW(changes.names[slot], name);
    }
    if (put_value(L"ProtectedV3", &changes, sizeof(changes))) {
        app.protection = changes;
        if (app.guards_only) {
            refresh_processes();
        }
        notice(L"已更新标准优化的保护名单。");
    } else {
        notice(L"保护名单保存失败。");
    }
}

static void process_detail(UINT index) {
    if (index >= (UINT)app.processes.count) {
        return;
    }
    ProcessRow row = app.processes.rows[index];
    if (app.guards_only) {
        toggle_protection(row.name);
        return;
    }
    WCHAR caption[600], memory[32], path[1024], info[260];
    format_size(memory, row.private_bytes);
    if (row.count == 1) {
        DWORD length = ARRAYSIZE(path);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row.pid);
        if (!p || !QueryFullProcessImageNameW(p, 0, path, &length)) {
            lstrcpyW(path, L"路径不可用");
        }
        if (p) {
            CloseHandle(p);
        }
        wsprintfW(info, L"PID  %lu", row.pid);
    } else {
        path[0] = 0;
        wsprintfW(info, L"同名进程  %lu 个", row.count);
    }
    BOOL protected = protected_name(&app.protection, row.name);
    wsprintfW(caption, L"%s    ·    专用工作集  %s\n%.200s\n\n%s\n%s", info, memory, path,
              row.rising >= 3 ? L"已连续三次增长，每次至少 1 MiB。"
                              : L"保护范围为同名进程，仅对标准优化生效。",
              protected ? L"要从保护名单移除吗？" : L"要添加到保护名单吗？");
    runtime.defer_samples = TRUE;
    if (MessageBoxW(app.window, caption, row.name, MB_YESNO | MB_DEFBUTTON2 | MB_ICONINFORMATION) ==
        IDYES) {
        toggle_protection(row.name);
    }
    runtime.defer_samples = FALSE;
}

static void scroll_page(int direction) {
    if (app.page == PROCESSES) {
        if (direction < 0 && app.page_offset) {
            app.page_offset -= PROC_PAGE_ROWS;
        }
        if (direction > 0 && app.page_offset + PROC_PAGE_ROWS < (UINT)app.processes.count) {
            app.page_offset += PROC_PAGE_ROWS;
        }
        ui_clear_icons();
    } else if (app.page == HISTORY) {
        if (direction < 0 && app.history_offset) {
            app.history_offset -= HISTORY_ROWS;
        }
        if (direction > 0 && app.history_offset + HISTORY_ROWS < app.history.count) {
            app.history_offset += HISTORY_ROWS;
        }
    }
    ui_refresh();
}

static void command(UINT id, UINT code) {
    if (code != BN_CLICKED && code != BN_DOUBLECLICKED) {
        return;
    }
    if (id >= CLEAN && id <= ROW + PROC_PAGE_ROWS &&
        (!IsWindowVisible(GetDlgItem(app.window, id)) || !IsWindowEnabled(GetDlgItem(app.window, id)))) {
        return;
    }
    if (runtime.preview && (id == CLEAN || id == HOME_AUTO || id == SAVE)) {
        notice(L"预览模式仅用于查看。");
        return;
    }
    if (id >= TAB && id < TAB + 4) {
        if (app.page != id - TAB) {
            set_page(id - TAB);
        }
        return;
    }
    if (id >= ROW && id < ROW + PROC_PAGE_ROWS) {
        if (code == BN_DOUBLECLICKED || app.guards_only || GetKeyState(VK_SPACE) < 0) {
            process_detail(app.page_offset + id - ROW);
        }
        return;
    }
    Settings *s = &app.draft;
    switch (id) {
    case CLEAN:
        begin_cleanup(app.settings.mode, FALSE);
        return;
    case EDIT_RULE:
        set_page(SETTINGS);
        return;
    case RECORDS:
        set_page(HISTORY);
        return;
    case HOME_AUTO: {
        Settings changes = app.settings;
        if (changes.enabled && app.monitor.paused) {
            reset_rule();
        } else {
            changes.enabled = !changes.enabled;
        }
        if (save_settings(changes) && changes.enabled && !app.elevated) {
            authorize(FALSE);
        }
        return;
    }
    case AUTO:
        s->enabled = !s->enabled;
        break;
    case ADAPTIVE:
        s->adaptive = !s->adaptive;
        break;
    case FULLSCREEN:
        s->game = !s->game;
        break;
    case AUTOSTART:
        app.draft_startup = !app.draft_startup;
        break;
    case UNIT: {
        s->unit = !s->unit;
        WCHAR text[24];
        DWORD value = app.settings.threshold;
        if (s->unit != app.settings.unit) {
            value = s->unit ? (DWORD)((app.sample.total * 85 / GIB) / 10) : 85;
        }
        format_value(text, value, s->unit);
        SetDlgItemTextW(app.window, VALUE, text);
        break;
    }
    case MODE:
    case THEME:
    case ANIMATION: {
        const WCHAR *const *labels = id == MODE ? mode_names : id == THEME ? theme_names : motion_names;
        DWORD *value = id == MODE ? &s->mode : id == THEME ? &s->theme : &s->motion;
        HMENU menu = CreatePopupMenu();
        if (!menu) {
            return;
        }
        for (UINT i = 0; i < 3; ++i) {
            AppendMenuW(menu, i == *value ? MF_CHECKED : MF_STRING, i + 1, labels[i]);
        }
        UINT selected = menu_at(menu, GetDlgItem(app.window, id));
        if (selected) {
            *value = selected - 1;
        }
        break;
    }
    case SAVE:
        save_draft();
        return;
    case GROUP:
    case GUARDS:
    case SORT:
        if (id == GROUP) {
            app.grouped = !app.grouped;
        }
        if (id == GUARDS) {
            app.guards_only = !app.guards_only;
        }
        if (id == SORT) {
            app.ascending = !app.ascending;
        }
        app.page_offset = 0;
        ui_clear_icons();
        app.processes.count = 0;
        refresh_processes();
        return;
    case PREV:
    case PRIOR:
        scroll_page(-1);
        return;
    case NEXT:
    case LATER:
        scroll_page(1);
        return;
    case RANGE:
        app.range = app.range == 5 ? 15 : app.range == 15 ? 60 : 5;
        break;
    default:
        return;
    }
    ui_refresh();
}

static LRESULT CALLBACK panel_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_LBUTTONUP) {
        show_window();
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT rect;
        GetClientRect(window, &rect);
        ui_tray_panel(dc, rect);
        EndPaint(window, &ps);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (runtime.recreated && msg == runtime.recreated) {
        update_tray(NIM_ADD);
        if (!runtime.added && app.in_tray) {
            show_window();
        }
        return 0;
    }
    switch (msg) {
    case WM_CREATE:
        app.window = window;
        app.dpi = GetDpiForWindow(window);
        ui_init();
        ChangeWindowMessageFilterEx(window, TRAY_EVENT, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(window, RESTORE_WINDOW, MSGFLT_ALLOW, NULL);
        if (runtime.recreated) {
            ChangeWindowMessageFilterEx(window, runtime.recreated, MSGFLT_ALLOW, NULL);
        }
        return 0;
    case WM_PAINT:
        ui_paint(window, NULL);
        return 0;
    case WM_PRINTCLIENT:
        ui_paint(window, (HDC)wp);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
        return ui_edit((HDC)wp);
    case WM_DRAWITEM:
        ui_draw((const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ui_layout(LOWORD(wp));
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        if (app.window && !app.settings.theme) {
            ui_theme();
        }
        break;
    case WM_MOUSEWHEEL:
        scroll_page(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1);
        return 0;
    case WM_MOUSEMOVE:
        ui_hover(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSELEAVE:
        ui_hover(-1, -1);
        return 0;
    case WM_TIMER:
        if (wp == SAMPLE_TIMER) {
            sample_now();
        } else if (wp == CHART_TIMER) {
            ui_motion();
        } else if (wp == HOVER_TIMER) {
            hide_panel();
        } else if (wp == FEEDBACK_TIMER) {
            KillTimer(window, FEEDBACK_TIMER);
            app.feedback[0] = 0;
            ui_refresh();
        }
        return 0;
    case WM_COMMAND:
        command(LOWORD(wp), HIWORD(wp));
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_MINIMIZE && minimize_to_tray()) {
            return 0;
        }
        break;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED && !app.in_tray && !minimize_to_tray()) {
            ui_release_cache();
        }
        if (wp == SIZE_RESTORED && app.in_tray && IsWindowVisible(window)) {
            app.in_tray = FALSE;
            ui_refresh();
        }
        break;
    case RESTORE_WINDOW:
        show_window();
        return 0;
    case TRAY_EVENT: {
        if ((runtime.v4 ? HIWORD(lp) : wp) != 1) {
            return 0;
        }
        UINT event = LOWORD(lp);
        if (event == NIN_POPUPOPEN) {
            show_panel();
        } else if (event == NIN_POPUPCLOSE) {
            hide_panel();
        } else if (event == WM_CONTEXTMENU || (!runtime.v4 && event == WM_RBUTTONUP)) {
            tray_menu();
        } else if (event == NIN_SELECT || event == NIN_KEYSELECT ||
                   (!runtime.v4 && event == WM_LBUTTONUP)) {
            show_window();
        }
        return 0;
    }
    case JOB_DONE:
        finish_cleanup();
        return 0;
    case REQUEST_AUTH:
        if (app.settings.enabled && !app.elevated && !app.monitor.paused) {
            authorize(FALSE);
        }
        return 0;
    case WM_CLOSE:
        if (!app.authorizing) {
            DestroyWindow(window);
        }
        return 0;
    case WM_DESTROY:
        if (runtime.worker) {
            finish_cleanup();
        }
        if (runtime.added) {
            update_tray(NIM_DELETE);
        }
        if (app.flyout) {
            DestroyWindow(app.flyout);
        }
        ui_destroy();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static int run(void) {
    int argc;
    LPWSTR *args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!args) {
        return 1;
    }
    BOOL resume = argc == 6 && !lstrcmpW(args[1], L"--resume");
    BOOL status = argc == 2 && !lstrcmpW(args[1], L"--status");
    BOOL privilege = argc == 2 && !lstrcmpW(args[1], L"--check-privilege");
    BOOL manual = argc == 2 && !lstrcmpW(args[1], L"--clean");
    BOOL tray = argc == 2 && !lstrcmpW(args[1], L"--tray");
    BOOL preview = argc == 2 && !lstrcmpW(args[1], L"--preview");
    DWORD parent = 0;
    if (resume) {
        WCHAR *digit = args[2];
        while (*digit >= L'0' && *digit <= L'9' && parent < 0x0FFFFFFF) {
            parent = parent * 10 + (DWORD)(*digit++ - L'0');
        }
        resume = parent && !*digit && args[5][0] >= L'0' && args[5][0] <= L'3';
        if (resume) {
            manual = args[3][0] == L'1';
            tray = args[4][0] == L'1';
            app.page = args[5][0] - L'0';
        }
    }
    LocalFree(args);
    if (status) {
        return report_status();
    }
    if (privilege) {
        DWORD error = enable_memory_privilege();
        char text[64];
        wsprintfA(text, "memory_privilege_error=%lu\r\n", error);
        write_stdout(text);
        return error ? 1 : 0;
    }
    if (argc != 1 && !resume && !manual && !tray && !preview) {
        return 2;
    }
    runtime.preview = preview;
    app.elevated = !preview && enable_memory_privilege() == ERROR_SUCCESS;
    if (resume) {
        if (!app.elevated) {
            MessageBoxW(NULL, L"此账户缺少内存优化所需的系统权限。", APP_TITLE, MB_ICONWARNING);
            return 1;
        }
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, parent);
        if (process) {
            WaitForSingleObject(process, 5000);
            CloseHandle(process);
        }
    }
    // Keep read-only previews separate from the user's running tray instance.
    const WCHAR *window_class = preview ? MAIN_CLASS L".Preview" : MAIN_CLASS;
    HANDLE instance = CreateMutexW(NULL, FALSE, preview ? MUTEX_NAME L".Preview" : MUTEX_NAME);
    if (!instance || GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(window_class, NULL);
        if (existing && !tray) {
            PostMessageW(existing, RESTORE_WINDOW, 0, 0);
        }
        if (instance) {
            CloseHandle(instance);
        }
        return existing || instance ? 0 : 1;
    }
    load_data();
    runtime.recreated = RegisterWindowMessageW(L"TaskbarCreated");
    HINSTANCE module = GetModuleHandleW(NULL);
    runtime.icon = LoadIconW(module, MAKEINTRESOURCEW(101));
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc),
        .style = CS_DBLCLKS,
        .lpfnWndProc = window_proc,
        .hInstance = module,
        .hIcon = runtime.icon,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .lpszClassName = window_class,
        .hIconSm = runtime.icon,
    };
    if (!RegisterClassExW(&wc)) {
        return 1;
    }
    wc.lpfnWndProc = panel_proc;
    wc.lpszClassName = FLYOUT_CLASS;
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    UINT dpi = GetDpiForSystem();
    RECT bounds = {0, 0, MulDiv(UI_WIDTH, dpi, 96), MulDiv(UI_HEIGHT, dpi, 96)};
    AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, dpi);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    HWND window = CreateWindowExW(
        0, window_class, APP_TITLE, style, max(work.left, (work.left + work.right - width) / 2),
        max(work.top, (work.top + work.bottom - height) / 2), width, height, NULL, NULL, module, NULL);
    if (!window) {
        return 1;
    }
    app.flyout = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, FLYOUT_CLASS, NULL,
                                 WS_POPUP, 0, 0, 0, 0, NULL, NULL, module, NULL);
    DWORD rounded = 2;
    if (app.flyout) {
        DwmSetWindowAttribute(app.flyout, 33, &rounded, sizeof(rounded));
    }
    if (app.page == PROCESSES) {
        refresh_processes();
    }
    sample_now();
    if (!tray || !minimize_to_tray()) {
        show_window();
    }
    if (manual && app.elevated) {
        begin_cleanup(app.settings.mode, FALSE);
    } else if (manual) {
        authorize(TRUE);
    } else if (!preview && app.settings.enabled && !app.elevated) {
        PostMessageW(window, REQUEST_AUTH, 0, 0);
    }
    MSG message;
    BOOL next;
    while ((next = GetMessageW(&message, NULL, 0, 0)) > 0) {
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    CloseHandle(instance);
    return next < 0 ? 1 : (int)message.wParam;
}

void entry(void) {
    ExitProcess((UINT)run());
}
