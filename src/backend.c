#define WIN32_LEAN_AND_MEAN
#include "backend.h"
#include <psapi.h>
#include <stddef.h>

// Native Windows information classes. Query-only features can be unavailable.
enum {
    SystemProcessInformation = 5,
    SystemMemoryListInformation = 80,
    SystemStoreInformation = 109,
    StoreCompressionInformation = 22,
    MemoryEmptyWorkingSets = 2,
    MemoryFlushModifiedList = 3,
    MemoryPurgeStandbyList = 4,
    MemoryPurgeLowPriorityStandbyList = 5,
};

typedef LONG(NTAPI *QuerySystemInformationFunction)(ULONG, PVOID, ULONG, PULONG);
typedef LONG(NTAPI *SetMemoryListFunction)(ULONG, PVOID, ULONG);

static QuerySystemInformationFunction system_query(void) {
    return (QuerySystemInformationFunction)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                          "NtQuerySystemInformation");
}

typedef struct {
    SIZE_T zero_pages;
    SIZE_T free_pages;
    SIZE_T modified_pages;
    SIZE_T modified_no_write_pages;
    SIZE_T bad_pages;
    SIZE_T standby_by_priority[8];
    SIZE_T repurposed_by_priority[8];
    SIZE_T modified_pagefile_pages;
} MemoryPageLists;

static DWORD to_mib(ULONGLONG bytes) {
    return (DWORD)(bytes / MIB);
}

BOOL sample_memory(MemorySample *sample) {
    MEMORYSTATUSEX status;
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        return FALSE;
    }
    sample->total = status.ullTotalPhys;
    sample->available = status.ullAvailPhys;
    sample->has_standby = FALSE;
    sample->standby = 0;
    sample->modified = 0;

    QuerySystemInformationFunction query = system_query();
    MemoryPageLists lists;
    if (query && query(SystemMemoryListInformation, &lists, sizeof(lists), NULL) >= 0) {
        SYSTEM_INFO system;
        GetSystemInfo(&system);
        SIZE_T standby_pages = 0;
        for (int i = 0; i < 8; ++i) {
            standby_pages += lists.standby_by_priority[i];
        }
        sample->standby = (ULONGLONG)standby_pages * system.dwPageSize;
        sample->modified = (lists.modified_pages + lists.modified_no_write_pages) * system.dwPageSize;
        if (sample->standby > sample->available) {
            sample->standby = sample->available;
        }
        if (sample->modified > sample->total - sample->available) {
            sample->modified = sample->total - sample->available;
        }
        sample->has_standby = TRUE;
    }
    return TRUE;
}

DWORD enable_memory_privilege(void) {
    LUID luid;
    if (!LookupPrivilegeValueW(NULL, L"SeProfileSingleProcessPrivilege", &luid)) {
        return GetLastError();
    }
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)) {
        return GetLastError();
    }
    TOKEN_PRIVILEGES privileges = {1, {{luid, SE_PRIVILEGE_ENABLED}}};
    AdjustTokenPrivileges(token, FALSE, &privileges, 0, NULL, NULL);
    DWORD error = GetLastError();
    CloseHandle(token);
    return error;
}

// Prefix of SYSTEM_PROCESS_INFORMATION through WorkingSetSize on Windows x64.
typedef struct {
    ULONG next, threads;
    LONGLONG private_ws;
    ULONG faults, peak_threads;
    ULONGLONG cycles, created, user_time, kernel_time;

    struct {
        USHORT bytes, capacity;
        WCHAR *buffer;
    } image;

    LONG priority;
    HANDLE pid, parent;
    ULONG handles, session;
    SIZE_T key, virtual_peak, virtual_bytes;
    ULONG page_faults;
    SIZE_T peak_ws, ws;
} SystemProcess;

_Static_assert(offsetof(SystemProcess, pid) == 80 && offsetof(SystemProcess, ws) == 144,
               "Requires Windows x64 process information layout");

static SystemProcess *snapshot(void) {
    QuerySystemInformationFunction query = system_query();
    if (!query) {
        return NULL;
    }
    ULONG size = 0;
    query(SystemProcessInformation, NULL, 0, &size);
    for (int i = 0; i < 3 && size && size < 64 * 1024 * 1024; i++) {
        ULONG capacity = size + 65536;
        void *data = HeapAlloc(GetProcessHeap(), 0, capacity);
        if (!data) {
            return NULL;
        }
        LONG status = query(SystemProcessInformation, data, capacity, &size);
        if (status >= 0) {
            return data;
        }
        HeapFree(GetProcessHeap(), 0, data);
        if (status != (LONG)0xc0000004) {
            break;
        }
    }
    return NULL;
}

static SystemProcess *next_process(SystemProcess *p) {
    return p->next ? (SystemProcess *)((BYTE *)p + p->next) : NULL;
}

static BOOL read_name(const SystemProcess *p, WCHAR *name) {
    UINT length = p->image.bytes / sizeof(WCHAR);
    if (!length || length >= NAME_CHARS || !p->image.buffer) {
        return FALSE;
    }
    CopyMemory(name, p->image.buffer, p->image.bytes);
    name[length] = 0;
    return TRUE;
}

BOOL protected_name(const Protection *list, const WCHAR *name) {
    for (int i = 0; i < MAX_PROTECTED; ++i) {
        if (list->names[i][0] && !lstrcmpiW(list->names[i], name)) {
            return TRUE;
        }
    }
    return FALSE;
}

// The hash only selects a bucket. Always compare the executable names
// (or the PID and birth time) before merging two observations.
enum { SLOTS = MAX_ROWS * 2 };

typedef struct {
    USHORT slot[SLOTS];
} ProcessIndex;

static USHORT *find_slot(ProcessIndex *map, const ProcessTable *table, const ProcessRow *row, BOOL group) {
    ULONG hash = row->pid;
    if (group) {
        hash = 0;
        for (const WCHAR *p = row->name; *p; ++p) {
            WCHAR letter = *p;
            if (letter >= L'A' && letter <= L'Z') {
                letter += L'a' - L'A';
            }
            hash = hash * 31 + letter;
        }
    } else {
        hash = (hash >> 2) * 2654435761u;
    }
    for (;;) {
        USHORT *slot = &map->slot[hash++ & (SLOTS - 1)];
        if (!*slot) {
            return slot;
        }
        const ProcessRow *old = &table->rows[*slot - 1];
        if (group ? !lstrcmpiW(old->name, row->name)
                  : old->pid == row->pid && old->creation == row->creation) {
            return slot;
        }
    }
}

BOOL list_memory(ProcessTable *table, BOOL group, BOOL ascending) {
    SystemProcess *head = snapshot();
    if (!head) {
        return FALSE;
    }
    ProcessTable *next = HeapAlloc(GetProcessHeap(), 0, sizeof(*next));
    if (!next) {
        HeapFree(GetProcessHeap(), 0, head);
        return FALSE;
    }
    next->count = 0;
    next->has_compressed = FALSE;
    next->compressed = 0;
    ProcessIndex previous = {0}, current = {0};
    for (int i = 0; i < table->count; ++i) {
        *find_slot(&previous, table, &table->rows[i], group) = (USHORT)(i + 1);
    }
    for (SystemProcess *p = head; p; p = next_process(p)) {
        ProcessRow item = {0};
        if (!read_name(p, item.name)) {
            continue;
        }
        if (!lstrcmpiW(item.name, L"Memory Compression") || !lstrcmpiW(item.name, L"MemCompression")) {
            next->compressed = p->ws;
            next->has_compressed = TRUE;
        }
        if (p->private_ws <= 0) {
            continue;
        }
        item.pid = HandleToULong(p->pid);
        item.creation = p->created;
        USHORT *slot = find_slot(&current, next, &item, group);
        if (!*slot) {
            if (next->count == MAX_ROWS) {
                continue;
            }
            next->rows[next->count++] = item;
            *slot = (USHORT)next->count;
        }
        ProcessRow *row = &next->rows[*slot - 1];
        ++row->count;
        row->private_bytes += (ULONGLONG)p->private_ws;
    }
    HeapFree(GetProcessHeap(), 0, head);
    for (int i = 0; i < next->count; ++i) {
        ProcessRow row = next->rows[i];
        USHORT position = *find_slot(&previous, table, &row, group);
        if (position) {
            ProcessRow *old = &table->rows[position - 1];
            row.delta = (LONGLONG)row.private_bytes - (LONGLONG)old->private_bytes;
            row.comparable = TRUE;
            if (row.delta >= (LONGLONG)MIB && old->count == row.count) {
                row.rising = old->rising + 1;
            }
        }
        int pos = i;
        while (pos && (ascending ? next->rows[pos - 1].private_bytes > row.private_bytes
                                 : next->rows[pos - 1].private_bytes < row.private_bytes)) {
            next->rows[pos] = next->rows[pos - 1];
            --pos;
        }
        next->rows[pos] = row;
    }
    table->count = next->count;
    table->compressed = next->compressed;
    table->has_compressed = next->has_compressed;
    CopyMemory(table->rows, next->rows, (SIZE_T)next->count * sizeof(ProcessRow));
    HeapFree(GetProcessHeap(), 0, next);
    return TRUE;
}

BOOL compressed_memory(ULONGLONG *bytes) {
    QuerySystemInformationFunction query = system_query();
    if (!query) {
        return FALSE;
    }

    struct {
        ULONG version, pid, working_set;
        SIZE_T original, compressed, unique;
        HANDLE partition;
    } compression = {0};

    struct {
        ULONG version, operation;
        void *data;
        ULONG length;
    } request = {1, StoreCompressionInformation, &compression, sizeof(compression)};

    for (ULONG version = 4; version >= 3; --version) {
        compression.version = version;
        if (query(SystemStoreInformation, &request, sizeof(request), NULL) >= 0) {
            *bytes = compression.working_set;
            return TRUE;
        }
        request.length = sizeof(compression) - sizeof(HANDLE);
    }
    return FALSE;
}

// Target background applications in the current session. Never trim the
// foreground process, critical processes, the shell, or protected names.
static DWORD trim_background(const Protection *protection) {
    DWORD session, foreground = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        return GetLastError();
    }
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
    SystemProcess *head = snapshot();
    if (!head) {
        return ERROR_NOT_READY;
    }
    for (SystemProcess *p = head; p; p = next_process(p)) {
        DWORD pid = HandleToULong(p->pid);
        WCHAR name[NAME_CHARS];
        if (!pid || pid == foreground || pid == GetCurrentProcessId() || p->session != session ||
            p->private_ws < (LONGLONG)(32 * MIB) || !read_name(p, name) ||
            protected_name(protection, name) || !lstrcmpiW(name, L"explorer.exe") ||
            !lstrcmpiW(name, L"dwm.exe") || !lstrcmpiW(name, L"ShellExperienceHost.exe")) {
            continue;
        }
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
        if (!process) {
            continue;
        }
        FILETIME birth, exit_time, kernel, user;
        BOOL critical = TRUE;
        if (IsProcessCritical(process, &critical) && !critical &&
            GetProcessTimes(process, &birth, &exit_time, &kernel, &user) &&
            (((ULONGLONG)birth.dwHighDateTime << 32) | birth.dwLowDateTime) == p->created) {
            K32EmptyWorkingSet(process);
        }
        CloseHandle(process);
    }
    HeapFree(GetProcessHeap(), 0, head);
    return ERROR_SUCCESS;
}

void clean_memory(CleanupResult *result, int mode, const Protection *protection) {
    ZeroMemory(result, sizeof(*result));
    result->error = enable_memory_privilege();
    if (result->error) {
        return;
    }
    SetMemoryListFunction set =
        (SetMemoryListFunction)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetSystemInformation");
    if (!set) {
        result->error = ERROR_PROC_NOT_FOUND;
        return;
    }
    HANDLE mutex = CreateMutexW(NULL, FALSE, L"Local\\MemoryCleanup.OneShot");
    DWORD error = GetLastError();
    if (!mutex) {
        result->error = error;
        return;
    }
    if (error == ERROR_ALREADY_EXISTS) {
        result->error = ERROR_BUSY;
        CloseHandle(mutex);
        return;
    }
    result->measured_before = sample_memory(&result->before);
    ULONG commands[] = {MemoryEmptyWorkingSets, MemoryFlushModifiedList, MemoryPurgeStandbyList};
    UINT count = ARRAYSIZE(commands);
    if (mode != DEEP) {
        if (mode == STANDARD) {
            result->error = trim_background(protection);
        }
        commands[0] = MemoryPurgeLowPriorityStandbyList;
        count = 1;
    }
    while (!result->error && result->completed < count) {
        ULONG command = commands[result->completed];
        result->status = set(SystemMemoryListInformation, &command, sizeof(command));
        if (result->status < 0) {
            break;
        }
        ++result->completed;
    }
    result->measured_after = sample_memory(&result->after);
    CloseHandle(mutex);
}

void write_stdout(const char *message) {
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written;
    if (output && output != INVALID_HANDLE_VALUE) {
        WriteFile(output, message, (DWORD)lstrlenA(message), &written, NULL);
    }
}

int report_status(void) {
    MemorySample sample;
    if (!sample_memory(&sample)) {
        return 1;
    }
    char text[192];
    wsprintfA(text, "total_mib=%lu available_mib=%lu", to_mib(sample.total), to_mib(sample.available));
    if (sample.has_standby) {
        wsprintfA(text + lstrlenA(text), " standby_mib=%lu", to_mib(sample.standby));
    }
    lstrcatA(text, "\r\n");
    write_stdout(text);
    return 0;
}
