// screenshot.h - PNG writing through the Windows Imaging Component (part of Windows).
#pragma once
#include <cstdint>
#include <string>

// Writes a 24-bit PNG from top-down BGRA pixels.  Requires COM on the calling thread.
bool SavePngBGRA(const std::wstring& path, const uint8_t* bgra, int width, int height, int pitch);
