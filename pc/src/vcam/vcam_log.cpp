#include "vcam_log.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>

namespace cumalica::vcam {

void vcam_log(const char* fmt, ...) {
    char line[320];
    int p = std::snprintf(line, sizeof(line), "[pid %lu] ", GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(line + p, sizeof(line) - p - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    n += p;
    line[n++] = '\r';
    line[n++] = '\n';
    HANDLE f = CreateFileW(L"C:\\Users\\Public\\cumalica_dbg.log", FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, line, DWORD(n), &w, nullptr);
    CloseHandle(f);
}

} // namespace cumalica::vcam
