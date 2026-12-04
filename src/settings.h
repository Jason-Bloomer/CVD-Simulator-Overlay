// settings.h - persistent user settings (%APPDATA%\CVDSimOverlay\settings.ini).
#pragma once
#include <string>
#include "simulation.h"

struct Settings {
    cvd::Mode mode = cvd::Mode::Deuteranopia;
    cvd::Layout layout = cvd::Layout::Full;
    cvd::DichromatModel model = cvd::DichromatModel::Brettel1997;
    cvd::Transfer transfer = cvd::Transfer::SRGB;
    float severity = 0.6f;         // anomalous trichromacy, 0..1
    float divider = 0.5f;          // wipe divider, fraction of width
    bool followMouse = false;      // wipe divider tracks the cursor
    bool labels = true;
    int monitor = 0;               // index into the monitor list (0 = primary)
    std::wstring hotkeyModifiers = L"Ctrl+Alt+Shift";
    int overlayConfig = 0;         // index of the last overlay window recipe proven to work
    int rotationOverride = -1;     // -1 = trust DXGI; 1..4 = DXGI_MODE_ROTATION value
    bool firstRun = true;

    static std::wstring Path();
    void Load();
    void Save() const;
};
