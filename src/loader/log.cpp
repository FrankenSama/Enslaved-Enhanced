#include "loader/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>

namespace eelog {
namespace {

CRITICAL_SECTION g_lock;
bool             g_ready = false;
HANDLE           g_file  = INVALID_HANDLE_VALUE;

/* A ceiling on the log. A plugin that logs in a loop, or a hook that calls
   itself, would otherwise write hundreds of megabytes before anyone could
   look. One real crash produced 271,967 lines in a single millisecond; this
   turns that into a bounded file with a note at the end. */
const unsigned long long kMaxLines = 200000;
unsigned long long       g_lines = 0;
bool                     g_capReported = false;

const char* LevelTag(int level) {
    switch (level) {
        case kWarn:  return "warn ";
        case kError: return "ERROR";
        default:     return "info ";
    }
}

/* Local wall clock with milliseconds, so two lines from the same second can
   still be ordered. */
void Stamp(char* out, size_t outSize) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snprintf_s(out, outSize, _TRUNCATE, "%02u:%02u:%02u.%03u",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

} // namespace

bool Open(const char* path) {
    InitializeCriticalSection(&g_lock);
    g_ready = true;

    if (path && *path) {
        // Keep the previous launch for comparison, replacing an older copy.
        std::string previous(path);
        previous += ".previous.log";
        MoveFileExA(path, previous.c_str(), MOVEFILE_REPLACE_EXISTING);

        g_file = CreateFileA(path,
                             FILE_APPEND_DATA,
                             FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL,
                             CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL,
                             NULL);
        if (g_file == INVALID_HANDLE_VALUE) {
            return false;
        }
    }
    return g_file != INVALID_HANDLE_VALUE;
}

void Close() {
    EnterCriticalSection(&g_lock);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&g_lock);
}

void Write(int level, const char* format, ...) {
    if (!g_ready) {
        return;
    }

    EnterCriticalSection(&g_lock);
    if (g_lines >= kMaxLines) {
        if (!g_capReported) {
            g_capReported = true;
            static const char kNotice[] =
                "[log] line limit reached - this usually means a plugin is logging in a\r\n"
                "[log] loop, or a hook is calling itself; no further lines will be written\r\n";
            DWORD written = 0;
            if (g_file != INVALID_HANDLE_VALUE) {
                WriteFile(g_file, kNotice, (DWORD)(sizeof(kNotice) - 1), &written, NULL);
            }
            OutputDebugStringA(kNotice);
        }
        LeaveCriticalSection(&g_lock);
        return;
    }
    ++g_lines;
    LeaveCriticalSection(&g_lock);

    char body[1800];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(body, sizeof(body), _TRUNCATE, format, args);
    va_end(args);

    /* Plugins often pass their own trailing newline; the line below already
       supplies CRLF, so strip it here to avoid blank lines in the log. */
    size_t bodyLength = strlen(body);
    while (bodyLength > 0 &&
           (body[bodyLength - 1] == '\n' || body[bodyLength - 1] == '\r')) {
        body[--bodyLength] = '\0';
    }

    char line[2048];
    char stamp[32];
    Stamp(stamp, sizeof(stamp));
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[%s] [%s] %s\r\n",
                stamp, LevelTag(level), body);

    EnterCriticalSection(&g_lock);
    if (g_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_file, line, (DWORD)strlen(line), &written, NULL);
    }
    LeaveCriticalSection(&g_lock);

    OutputDebugStringA(line);
}

void WriteHex(int level, const char* label, const void* data, size_t maxBytes) {
    const unsigned char* bytes = (const unsigned char*)data;
    if (!bytes) {
        return;
    }

    Write(level, "%s (%u bytes)", label ? label : "bytes", (unsigned)maxBytes);

    char row[128];
    for (size_t offset = 0; offset < maxBytes; offset += 16) {
        size_t count = maxBytes - offset;
        if (count > 16) {
            count = 16;
        }
        int used = _snprintf_s(row, sizeof(row), _TRUNCATE, "    +%04X  ", (unsigned)offset);
        for (size_t i = 0; i < count && used > 0 && used < (int)sizeof(row); ++i) {
            used += _snprintf_s(row + used, sizeof(row) - used, _TRUNCATE, "%02X ",
                                bytes[offset + i]);
        }
        Write(level, "%s", row);
    }
}

} // namespace eelog
