#define WIN32_LEAN_AND_MEAN
#include "policy.h"

BOOL valid_rule(const Settings *s) {
    return s->enabled <= 1 && s->unit <= 1 && s->threshold >= 1 &&
           s->threshold <= (s->unit ? 65535 : 100) && s->seconds <= 600 && s->critical >= 1 &&
           s->critical <= 100 && s->delay <= 600 && s->cooldown >= 1 && s->cooldown <= 120 &&
           s->mode <= DEEP && s->game <= 1 && s->theme <= 2 && s->motion <= 2 && s->adaptive <= 1;
}

BOOL parse_threshold(const WCHAR *text, BOOL decimal, DWORD *result) {
    if (*text < L'0' || *text > L'9') {
        return FALSE;
    }
    DWORD value = 0;
    while (*text >= L'0' && *text <= L'9') {
        value = value * 10 + (DWORD)(*text++ - L'0');
        if (value > 65535) {
            return FALSE;
        }
    }
    if (decimal) {
        value *= 10;
        if (*text == L'.' || *text == L',') {
            ++text;
            if (*text < L'0' || *text > L'9') {
                return FALSE;
            }
            value += (DWORD)(*text++ - L'0');
        }
    }
    if (*text || value > 65535) {
        return FALSE;
    }
    *result = value;
    return TRUE;
}

// Consider only consecutive observations. A sleep, stale reading or game
// resets the dwell time. A high-water event can escalate once to critical.
int evaluate(Monitor *m, const Settings *s, ULONGLONG now, ULONGLONG used, ULONGLONG total,
             BOOL fullscreen) {
    m->fullscreen = s->game && fullscreen;
    if (!s->enabled || !total || m->paused || m->fullscreen || (m->previous && now - m->previous > 12000)) {
        m->high_since = m->critical_since = 0;
    }
    m->previous = now;
    if (!s->enabled || !total || m->paused || m->fullscreen) {
        return -1;
    }
    BOOL high = s->unit ? used * 10 >= GIB * s->threshold : used * 100 >= total * s->threshold;
    BOOL critical = s->adaptive && used * 100 >= total * s->critical;
    if (!high) {
        m->high_since = 0;
    } else if (!m->high_since) {
        m->high_since = now;
    }
    if (!critical) {
        m->critical_since = 0;
    } else if (!m->critical_since) {
        m->critical_since = now;
    }
    if (!high && !critical) {
        m->handled = 0;
    }
    if (now < m->backoff || (m->last_job && now - m->last_job < s->cooldown * 60000ULL)) {
        return -1;
    }
    if (critical && m->handled < 2 && now - m->critical_since >= s->delay * 1000ULL) {
        return DEEP;
    }
    if (high && !m->handled && now - m->high_since >= s->seconds * 1000ULL) {
        return (int)s->mode;
    }
    return -1;
}

void policy_finished(Monitor *m, ULONGLONG now, BOOL succeeded, LONG gain, BOOL automatic) {
    m->last_job = now;
    if (!automatic) {
        return;
    }
    if (succeeded && gain >= 64) {
        m->misses = 0;
    } else if (++m->misses >= 2) {
        m->backoff = now + 30 * 60000ULL;
        m->misses = 0;
    }
}
