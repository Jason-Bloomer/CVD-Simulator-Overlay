// log.h - tiny diagnostic log: %APPDATA%\CVDSimOverlay\overlay.log (rewritten each start).
#pragma once
#include <string>

void LogInit();
void Log(const wchar_t* fmt, ...);
std::wstring LogPath();
