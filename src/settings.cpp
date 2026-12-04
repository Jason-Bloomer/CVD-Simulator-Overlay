// settings.cpp
#include "settings.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cwchar>

std::wstring Settings::Path() {
    PWSTR appdata = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata))) {
        dir = appdata;
        CoTaskMemFree(appdata);
    } else {
        wchar_t buf[MAX_PATH];
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        dir = buf;
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
    }
    dir += L"\\CVDSimOverlay";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}

namespace {
const wchar_t* kSec = L"Overlay";

int ReadInt(const std::wstring& f, const wchar_t* key, int def, int lo, int hi) {
    int v = static_cast<int>(GetPrivateProfileIntW(kSec, key, def, f.c_str()));
    return std::clamp(v, lo, hi);
}
float ReadFloat(const std::wstring& f, const wchar_t* key, float def, float lo, float hi) {
    wchar_t buf[64];
    GetPrivateProfileStringW(kSec, key, L"", buf, 64, f.c_str());
    if (!buf[0]) return def;
    float v = static_cast<float>(wcstod(buf, nullptr));
    return std::clamp(v, lo, hi);
}
void WriteInt(const std::wstring& f, const wchar_t* key, int v) {
    WritePrivateProfileStringW(kSec, key, std::to_wstring(v).c_str(), f.c_str());
}
void WriteFloat(const std::wstring& f, const wchar_t* key, float v) {
    wchar_t buf[64];
    swprintf(buf, 64, L"%.3f", v);
    WritePrivateProfileStringW(kSec, key, buf, f.c_str());
}
} // namespace

void Settings::Load() {
    const std::wstring f = Path();
    if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) { firstRun = true; return; }
    firstRun = false;
    mode = static_cast<cvd::Mode>(ReadInt(f, L"Mode", int(mode), 0, int(cvd::Mode::Count) - 1));
    layout = static_cast<cvd::Layout>(ReadInt(f, L"Layout", int(layout), 0, int(cvd::Layout::Count) - 1));
    model = static_cast<cvd::DichromatModel>(ReadInt(f, L"DichromatModel", int(model), 0, int(cvd::DichromatModel::Count) - 1));
    transfer = static_cast<cvd::Transfer>(ReadInt(f, L"Transfer", int(transfer), 0, int(cvd::Transfer::Count) - 1));
    severity = ReadFloat(f, L"Severity", severity, 0.0f, 1.0f);
    divider = ReadFloat(f, L"Divider", divider, 0.02f, 0.98f);
    followMouse = ReadInt(f, L"DividerFollowsMouse", followMouse, 0, 1) != 0;
    labels = ReadInt(f, L"Labels", labels, 0, 1) != 0;
    monitor = ReadInt(f, L"Monitor", monitor, 0, 63);
    overlayConfig = ReadInt(f, L"OverlayConfig", overlayConfig, 0, 63);
    rotationOverride = ReadInt(f, L"RotationOverride", rotationOverride, -1, 4);
    wchar_t buf[128];
    GetPrivateProfileStringW(kSec, L"HotkeyModifiers", hotkeyModifiers.c_str(), buf, 128, f.c_str());
    hotkeyModifiers = buf;
}

void Settings::Save() const {
    const std::wstring f = Path();
    WriteInt(f, L"Mode", int(mode));
    WriteInt(f, L"Layout", int(layout));
    WriteInt(f, L"DichromatModel", int(model));
    WriteInt(f, L"Transfer", int(transfer));
    WriteFloat(f, L"Severity", severity);
    WriteFloat(f, L"Divider", divider);
    WriteInt(f, L"DividerFollowsMouse", followMouse ? 1 : 0);
    WriteInt(f, L"Labels", labels ? 1 : 0);
    WriteInt(f, L"Monitor", monitor);
    WriteInt(f, L"OverlayConfig", overlayConfig);
    WriteInt(f, L"RotationOverride", rotationOverride);
    WritePrivateProfileStringW(kSec, L"HotkeyModifiers", hotkeyModifiers.c_str(), f.c_str());
}
