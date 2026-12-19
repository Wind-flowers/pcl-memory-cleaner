#pragma once

#include "backend.h"

// Persisted as SettingsV3. Keep DWORD field order stable for existing profiles.
// The threshold is a percentage or tenths of a GiB. Cooldown is in minutes.
typedef struct {
    DWORD enabled, unit, threshold;
    DWORD seconds, critical, delay, cooldown, mode, game, theme, motion, adaptive;
} Settings;

// All times are monotonic milliseconds. The monitor is reset on each launch.
typedef struct {
    ULONGLONG high_since, critical_since, last_job, previous, backoff;
    UINT handled, misses;
    BOOL paused, fullscreen;
} Monitor;

BOOL valid_rule(const Settings *settings);
BOOL parse_threshold(const WCHAR *text, BOOL decimal, DWORD *value);
int evaluate(Monitor *monitor, const Settings *settings, ULONGLONG now, ULONGLONG used, ULONGLONG total,
             BOOL fullscreen);
void policy_finished(Monitor *monitor, ULONGLONG now, BOOL succeeded, LONG gain, BOOL automatic);
