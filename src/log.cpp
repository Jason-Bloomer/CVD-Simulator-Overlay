// log.cpp
#include "log.h"
#include "settings.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace {
std::mutex g_logMutex;
std::wstring g_logPath;
}

std::wstring LogPath() { return g_logPath; }

void LogInit() {
    std::wstring ini = Settings::Path();
    g_logPath = ini.substr(0, ini.find_last_of(L"\\/")) + L"\\overlay.log";
    FILE* f = _wfopen(g_logPath.c_str(), L"wb");   // truncate
    if (f) {
        const unsigned char bom[] = { 0xEF, 0xBB, 0xBF };
        fwrite(bom, 1, 3, f);
        fclose(f);
    }
}

void Log(const wchar_t* fmt, ...) {
    wchar_t msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vswprintf(msg, 1024, fmt, ap);
    va_end(ap);

    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[1200];
    swprintf(line, 1200, L"%02d:%02d:%02d.%03d  %ls\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);

    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return;
    std::string utf8(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line, -1, &utf8[0], n, nullptr, nullptr);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logPath.empty()) return;
    FILE* f = _wfopen(g_logPath.c_str(), L"ab");
    if (!f) return;
    fwrite(utf8.data(), 1, utf8.size(), f);
    fclose(f);
    OutputDebugStringW(line);
}
