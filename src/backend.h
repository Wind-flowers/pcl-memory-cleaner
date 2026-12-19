#pragma once

#include <windows.h>

#define MIB 1048576ULL
#define GIB (1024ULL * MIB)

enum { LIGHT, STANDARD, DEEP };

enum { MAX_PROTECTED = 24, NAME_CHARS = 128, MAX_ROWS = 1024 };

typedef struct {
    ULONGLONG total;
    ULONGLONG available;
    ULONGLONG standby;
    ULONGLONG modified;
    BOOL has_standby;
} MemorySample;

typedef struct {
    MemorySample before, after;
    BOOL measured_before, measured_after;
    DWORD error;
    LONG status;
    unsigned int completed;
} CleanupResult;

typedef struct {
    WCHAR names[MAX_PROTECTED][NAME_CHARS];
} Protection;

typedef struct {
    WCHAR name[NAME_CHARS];
    DWORD pid, count, rising;
    ULONGLONG private_bytes, creation;
    LONGLONG delta;
    BOOL comparable;
} ProcessRow;

typedef struct {
    ProcessRow rows[MAX_ROWS];
    int count;
    ULONGLONG compressed;
    BOOL has_compressed;
} ProcessTable;

BOOL sample_memory(MemorySample *sample);
BOOL compressed_memory(ULONGLONG *bytes);
DWORD enable_memory_privilege(void);
BOOL list_memory(ProcessTable *table, BOOL group, BOOL ascending);
BOOL protected_name(const Protection *list, const WCHAR *name);
void clean_memory(CleanupResult *result, int mode, const Protection *protection);
void write_stdout(const char *message);
int report_status(void);
