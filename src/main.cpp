// main.cpp - Live Colour-Vision Simulator Overlay for Windows 10 (2004+) / 11.
//
// Threads
//   UI thread     : hidden controller window (tray icon, global hotkeys, menus),
//                   owns the overlay window and all settings.
//   Render thread : D3D11 device, Desktop Duplication, shader pass, Present.
//                   Never blocks on the UI thread (only PostMessage), so the UI
//                   thread may safely wait for it.
//
// The overlay is a top-most, click-through (WS_EX_LAYERED | WS_EX_TRANSPARENT),
// never-activated window excluded from screen capture (WDA_EXCLUDEFROMCAPTURE),
// so Desktop Duplication sees the desktop *underneath* it.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "capture.h"
#include "log.h"
#include "renderer.h"
#include "resource.h"
#include "settings.h"
#include "simulation.h"
#include "textlabel.h"

using Microsoft::WRL::ComPtr;
using namespace cvd;

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#ifndef WS_EX_NOREDIRECTIONBITMAP
#define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif

namespace {

constexpr wchar_t kAppName[] = L"CVD Simulator Overlay";
constexpr wchar_t kControllerClass[] = L"CVDSimOverlay.Controller";
constexpr wchar_t kOverlayClass[] = L"CVDSimOverlay.Overlay";

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_RENDER_NOTIFY = WM_APP + 2;   // lParam = new std::wstring*, wParam = NotifyKind
constexpr UINT WM_PROBE_RESULT = WM_APP + 3;    // wParam: 1 = overlay invisible to capture, 0 = leaked
constexpr UINT_PTR TIMER_TOPMOST = 1;
constexpr UINT_PTR TIMER_SAVE = 2;
constexpr UINT_PTR TIMER_CLICKTEST = 3;

enum NotifyKind : WPARAM { NOTIFY_INFO = 0, NOTIFY_ERROR = 1, NOTIFY_SCREENSHOT = 2 };

// Global hotkey ids
enum : int {
    HK_NEXT = 1, HK_PREV, HK_VIEW, HK_DIV_LEFT, HK_DIV_RIGHT, HK_FOLLOW, HK_SEV_UP, HK_SEV_DOWN,
    HK_MODEL, HK_PAUSE, HK_MONITOR, HK_LABELS, HK_SHOT, HK_HELP, HK_QUIT,
    HK_MODE0 = 100   // + mode index
};

// Tray menu command ids
enum : UINT {
    ID_MODE = 1000, ID_LAYOUT = 1100, ID_SEVERITY = 1200, ID_MODEL = 1300, ID_TRANSFER = 1400,
    ID_MONITOR = 1500, ID_LABELS = 1600, ID_FOLLOW, ID_PAUSE, ID_SHOT, ID_HELP, ID_OPEN_SHOTS,
    ID_OPEN_SETTINGS, ID_ABOUT, ID_EXIT
};

struct MonitorEntry {
    HMONITOR handle = nullptr;
    RECT rect{};
    bool primary = false;
    std::wstring device;
};

struct Hotkey {
    int id;
    UINT vk;
    const wchar_t* key;
    bool repeat;
};

const Hotkey kHotkeys[] = {
    { HK_NEXT, 'C', L"C", false },          { HK_PREV, 'Z', L"Z", false },
    { HK_VIEW, 'V', L"V", false },          { HK_DIV_LEFT, VK_OEM_COMMA, L",", true },
    { HK_DIV_RIGHT, VK_OEM_PERIOD, L".", true }, { HK_FOLLOW, 'D', L"D", false },
    { HK_SEV_UP, VK_PRIOR, L"PgUp", true }, { HK_SEV_DOWN, VK_NEXT, L"PgDn", true },
    { HK_MODEL, 'B', L"B", false },         { HK_PAUSE, 'H', L"H", false },
    { HK_MONITOR, 'M', L"M", false },       { HK_LABELS, 'L', L"L", false },
    { HK_SHOT, 'P', L"P", false },          { HK_HELP, VK_F1, L"F1", false },
    { HK_QUIT, 'Q', L"Q", false },
};

// Ways to build a click-through, capture-excluded overlay window.  Which ones
// Windows accepts is undocumented and varies between builds (on some Windows 11
// builds SetWindowDisplayAffinity rejects certain layered windows), so they are
// tried in order of preference.  Each candidate must also pass a runtime test
// proving that Desktop Duplication really cannot see it.
struct OverlayConfig {
    Presenter presenter;
    bool layeredAtCreate;      // WS_EX_LAYERED | WS_EX_TRANSPARENT passed to CreateWindowEx
    bool showBeforeAffinity;   // window visible when the affinity is set
    const wchar_t* name;
};
const OverlayConfig kOverlayConfigs[] = {
    { Presenter::DirectComposition, false, false, L"composition; affinity before click-through styles" },
    { Presenter::DirectComposition, false, true,  L"composition; shown, affinity, then click-through styles" },
    { Presenter::DirectComposition, true,  false, L"composition; layered at creation" },
    { Presenter::DirectComposition, true,  true,  L"composition; layered at creation, shown before affinity" },
    { Presenter::Hwnd,              false, false, L"redirected; affinity before click-through styles" },
    { Presenter::Hwnd,              true,  false, L"redirected; layered at creation" },
    { Presenter::Hwnd,              true,  true,  L"redirected; layered at creation, shown before affinity" },
};
constexpr int kOverlayConfigCount = int(sizeof(kOverlayConfigs) / sizeof(kOverlayConfigs[0]));

constexpr int kProbeSize = 6;   // px, drawn at the overlay's top-left corner for ~2 s at start-up

ULONGLONG Now() { return GetTickCount64(); }

OSVERSIONINFOW WindowsVersion() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{ sizeof(vi) };
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto fn = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    if (fn) fn(&vi);
    return vi;
}

bool WindowsBuildAtLeast(DWORD build) {
    OSVERSIONINFOW vi = WindowsVersion();
    if (vi.dwMajorVersion != 10) return vi.dwMajorVersion > 10;
    return vi.dwBuildNumber >= build;
}

// Same mapping as ToTexel() in shaders.hlsl.
POINT ToTexelCPU(int x, int y, int W, int H, int texW, int texH, int rotation) {
    x = std::clamp(x, 0, W - 1);
    y = std::clamp(y, 0, H - 1);
    POINT t{ x, y };
    if (rotation == 2)      t = { y, W - 1 - x };
    else if (rotation == 3) t = { W - 1 - x, H - 1 - y };
    else if (rotation == 4) t = { H - 1 - y, x };
    t.x = std::clamp<LONG>(t.x, 0, texW - 1);
    t.y = std::clamp<LONG>(t.y, 0, texH - 1);
    return t;
}

void EnablePerMonitorDpiAwareness() {
    using SetCtxFn = BOOL(WINAPI*)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto fn = user32 ? reinterpret_cast<SetCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")) : nullptr;
    if (fn) fn(reinterpret_cast<HANDLE>(static_cast<LONG_PTR>(-4)));  // PER_MONITOR_AWARE_V2 (manifest also sets it)
}

UINT ParseModifiers(const std::wstring& text, std::wstring* display) {
    UINT mods = 0;
    std::wstring lower;
    for (wchar_t c : text) lower.push_back(static_cast<wchar_t>(towlower(c)));
    if (lower.find(L"ctrl") != std::wstring::npos || lower.find(L"control") != std::wstring::npos) mods |= MOD_CONTROL;
    if (lower.find(L"alt") != std::wstring::npos) mods |= MOD_ALT;
    if (lower.find(L"shift") != std::wstring::npos) mods |= MOD_SHIFT;
    if (lower.find(L"win") != std::wstring::npos) mods |= MOD_WIN;
    if (mods == 0) mods = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
    display->clear();
    auto add = [&](const wchar_t* s) { if (!display->empty()) *display += L"+"; *display += s; };
    if (mods & MOD_CONTROL) add(L"Ctrl");
    if (mods & MOD_ALT) add(L"Alt");
    if (mods & MOD_SHIFT) add(L"Shift");
    if (mods & MOD_WIN) add(L"Win");
    return mods;
}

std::wstring ScreenshotFolder() {
    PWSTR pics = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics))) {
        dir = pics;
        CoTaskMemFree(pics);
    } else {
        dir = L".";
    }
    dir += L"\\CVD Simulator";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::string LoadShaderSource() {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_SHADERS), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (!res) return {};
    HGLOBAL h = LoadResource(nullptr, res);
    const char* data = h ? static_cast<const char*>(LockResource(h)) : nullptr;
    DWORD size = SizeofResource(nullptr, res);
    return data ? std::string(data, size) : std::string();
}

// ----------------------------------------------------------------------------
class App {
public:
    int Run(HINSTANCE inst);

private:
    // ---- shared state (UI writes, render thread snapshots) ----
    struct Shared {
        Settings s;
        HMONITOR monitor = nullptr;
        RECT monitorRect{};
        std::wstring toast;
        ULONGLONG toastUntil = 0;
        ULONGLONG helpUntil = 0;
        bool helpPinned = false;
        std::wstring modsText;
    };

    // UI thread
    static LRESULT CALLBACK ControllerProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK OverlayProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT HandleController(HWND, UINT, WPARAM, LPARAM);
    bool CreateOverlayWindow(int index);
    bool OpenOverlay(int firstIndex);
    void AdvanceOverlayConfig(const std::wstring& reason, bool captureLeak);
    void ShowOverlayFatal(const std::wstring& reason);
    void EnumerateMonitors();
    void PositionOverlay();
    void RegisterHotkeys();
    void UnregisterHotkeys();
    void AddTrayIcon();
    void RemoveTrayIcon();
    void Balloon(const std::wstring& title, const std::wstring& text, bool error = false);
    void ShowTrayMenu();
    void OnCommand(UINT id);
    void OnHotkey(int id);
    template <class F> void Mutate(F&& f, const std::wstring& toast = {});
    std::wstring CurrentDescription();
    void SetMode(Mode m);
    void SetPaused(bool paused);
    void SwitchMonitor(int index);
    void SuspendGraphics();
    void ResumeGraphics();
    void ClickThroughSelfTest();
    void Quit();

    // render thread
    void RenderThread();
    bool InitGraphics(std::wstring* error, HRESULT* hr);
    void TeardownGraphics();
    void BuildLabels(const Shared& st, int W, int H, int divider, float scale, ULONGLONG now,
                     bool forScreenshot, std::vector<LabelDraw>* out);
    void Notify(NotifyKind kind, const std::wstring& text);
    void StartProbe();
    bool ProbeLeaked(int rotation, int W, int H);

    HINSTANCE inst_ = nullptr;
    HWND controller_ = nullptr;
    HWND overlay_ = nullptr;
    HICON icon_ = nullptr, iconSmall_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    std::vector<MonitorEntry> monitors_;
    std::vector<std::wstring> failedHotkeys_;
    bool trayAdded_ = false;
    bool paused_ = false;
    bool clickTestDone_ = false;
    int configIndex_ = 0;
    std::wstring lastOverlayError_;

    std::mutex mutex_;
    Shared shared_;
    std::atomic<uint64_t> version_{ 1 };

    std::string shaderSource_;
    std::thread renderThread_;
    std::atomic<bool> quit_{ false };
    std::atomic<bool> releaseRequested_{ false };
    std::atomic<bool> reinitRequested_{ false };
    std::atomic<bool> screenshotRequested_{ false };
    std::atomic<int> presenter_{ 0 };
    std::atomic<bool> probeRequested_{ false };
    HANDLE wakeEvent_ = nullptr;
    HANDLE releasedEvent_ = nullptr;

    // render-thread-only objects
    ComPtr<ID3D11Device> device_;
    DesktopCapture capture_;
    Renderer renderer_;
    LabelCache labels_;
    bool gfxUp_ = false;
    // capture-exclusion probe (render thread)
    LabelTexture probeTex_;
    unsigned int probePixels_[kProbeSize * kProbeSize] = {};
    bool probeActive_ = false;
    int probePresents_ = 0;
    ULONGLONG probeStart_ = 0;
};

App* g_app = nullptr;

// ============================================================================
// UI thread
// ============================================================================
int App::Run(HINSTANCE inst) {
    inst_ = inst;
    g_app = this;

    if (!WindowsBuildAtLeast(19041)) {
        MessageBoxW(nullptr,
                    L"This tool needs Windows 10 version 2004 (build 19041) or newer.\n\n"
                    L"It relies on WDA_EXCLUDEFROMCAPTURE so that the overlay can capture the desktop "
                    L"underneath itself without a feedback loop.",
                    kAppName, MB_ICONERROR);
        return 1;
    }
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\CVDSimOverlay.SingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"CVD Simulator Overlay is already running (see the notification area).", kAppName,
                    MB_ICONINFORMATION);
        return 0;
    }
    EnablePerMonitorDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    shaderSource_ = LoadShaderSource();
    if (shaderSource_.empty()) {
        MessageBoxW(nullptr, L"Embedded shader resource is missing.", kAppName, MB_ICONERROR);
        return 1;
    }

    shared_.s.Load();
    LogInit();
    {
        OSVERSIONINFOW vi = WindowsVersion();
        Log(L"CVD Simulator Overlay 1.1 starting; Windows %lu.%lu build %lu",
            vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber);
    }
    ParseModifiers(shared_.s.hotkeyModifiers, &shared_.modsText);

    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    releasedEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    icon_ = static_cast<HICON>(LoadImageW(inst_, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    iconSmall_ = static_cast<HICON>(LoadImageW(inst_, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = ControllerProc;
    wc.hInstance = inst_;
    wc.lpszClassName = kControllerClass;
    wc.hIcon = icon_;
    wc.hIconSm = iconSmall_;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = OverlayProc;
    wc.lpszClassName = kOverlayClass;
    wc.hCursor = nullptr;
    RegisterClassExW(&wc);

    controller_ = CreateWindowExW(0, kControllerClass, kAppName, WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst_, nullptr);
    if (!controller_) return 1;
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    EnumerateMonitors();
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const RECT& r = monitors_[i].rect;
        Log(L"monitor %zu: %ls %ldx%ld at (%ld,%ld)%ls", i + 1, monitors_[i].device.c_str(), r.right - r.left,
            r.bottom - r.top, r.left, r.top, monitors_[i].primary ? L" primary" : L"");
    }
    {
        int saved = std::clamp(shared_.s.overlayConfig, 0, kOverlayConfigCount - 1);
        if (!OpenOverlay(saved) && !(saved > 0 && OpenOverlay(0))) {
            ShowOverlayFatal(L"Windows refused to exclude the overlay window from screen capture "
                             L"with every window configuration that was tried.");
            return 1;
        }
    }
    probeRequested_ = true;

    AddTrayIcon();
    RegisterHotkeys();

    renderThread_ = std::thread(&App::RenderThread, this);
    ShowWindow(overlay_, SW_SHOWNOACTIVATE);

    SetTimer(controller_, TIMER_TOPMOST, 2000, nullptr);
    SetTimer(controller_, TIMER_CLICKTEST, 1500, nullptr);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shared_.s.firstRun) {
            shared_.helpUntil = Now() + 15000;
        } else {
            shared_.toast = CurrentDescription();
            shared_.toastUntil = Now() + 2000;
        }
        version_++;
    }
    std::wstring hello = L"Running. Press " + shared_.modsText + L"+F1 for hotkeys, or right-click this icon.";
    if (!failedHotkeys_.empty()) {
        hello += L"\nSome hotkeys are used by another program:";
        for (auto& k : failedHotkeys_) hello += L" " + k;
    }
    Balloon(kAppName, hello, !failedHotkeys_.empty());

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // shutdown
    quit_ = true;
    SetEvent(wakeEvent_);
    if (renderThread_.joinable()) renderThread_.join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shared_.s.firstRun = false;
        shared_.s.Save();
    }
    UnregisterHotkeys();
    RemoveTrayIcon();
    if (overlay_) DestroyWindow(overlay_);
    if (controller_) DestroyWindow(controller_);
    CloseHandle(wakeEvent_);
    CloseHandle(releasedEvent_);
    CoUninitialize();
    if (single) { ReleaseMutex(single); CloseHandle(single); }
    return 0;
}

bool App::CreateOverlayWindow(int index) {
    const OverlayConfig& c = kOverlayConfigs[index];
    const DWORD clickThrough = WS_EX_LAYERED | WS_EX_TRANSPARENT;
    DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    if (c.presenter == Presenter::DirectComposition) ex |= WS_EX_NOREDIRECTIONBITMAP;
    if (c.layeredAtCreate) ex |= clickThrough;

    HWND w = CreateWindowExW(ex, kOverlayClass, L"CVD Simulator (overlay)", WS_POPUP, 0, 0, 16, 16,
                             nullptr, nullptr, inst_, nullptr);
    if (!w) {
        Log(L"overlay config %d (%ls): CreateWindowEx failed, error %lu", index, c.name, GetLastError());
        return false;
    }
    overlay_ = w;
    PositionOverlay();
    const bool redirected = c.presenter == Presenter::Hwnd;
    // A redirected layered window is invisible until it gets its attributes.
    // When shown before the affinity call it starts almost transparent.
    if (redirected && c.layeredAtCreate)
        SetLayeredWindowAttributes(w, 0, c.showBeforeAffinity ? 1 : 255, LWA_ALPHA);
    if (c.showBeforeAffinity) ShowWindow(w, SW_SHOWNOACTIVATE);

    // The heart of the approach: exclude the overlay from every capture,
    // including our own Desktop Duplication, so we see what is underneath.
    SetLastError(0);
    BOOL ok = SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE);
    DWORD err = GetLastError();
    DWORD affinity = 0xFFFFFFFF;
    GetWindowDisplayAffinity(w, &affinity);
    Log(L"overlay config %d (%ls): SetWindowDisplayAffinity -> %ls, error %lu, affinity now 0x%lX",
        index, c.name, ok ? L"OK" : L"FAILED", err, affinity);
    auto fail = [&](const wchar_t* why) {
        wchar_t buf[256];
        swprintf(buf, 256, L"%ls (configuration %d, Windows error %lu)", why, index, err);
        lastOverlayError_ = buf;
        DestroyWindow(w);
        overlay_ = nullptr;
        return false;
    };
    if (!ok) return fail(L"SetWindowDisplayAffinity failed");

    if (!c.layeredAtCreate) {
        SetWindowLongPtrW(w, GWL_EXSTYLE, GetWindowLongPtrW(w, GWL_EXSTYLE) | clickThrough);
        if (redirected) SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
        SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        const LONG_PTR now = GetWindowLongPtrW(w, GWL_EXSTYLE);
        affinity = 0xFFFFFFFF;
        GetWindowDisplayAffinity(w, &affinity);
        Log(L"  after adding click-through styles: exstyle 0x%08lX, affinity 0x%lX",
            static_cast<unsigned long>(now), affinity);
        if ((now & clickThrough) != clickThrough) return fail(L"click-through styles could not be applied");
        if (affinity != WDA_EXCLUDEFROMCAPTURE) {
            SetLastError(0);
            ok = SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE);
            err = GetLastError();
            Log(L"  re-applying affinity -> %ls, error %lu", ok ? L"OK" : L"FAILED", err);
            if (!ok) return fail(L"SetWindowDisplayAffinity failed after adding click-through styles");
        }
    } else if (redirected && c.showBeforeAffinity) {
        SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
    }
    // GetWindowDisplayAffinity is only logged, not trusted: the runtime capture
    // probe (render thread) is what proves the exclusion really works.
    configIndex_ = index;
    presenter_ = int(c.presenter);
    return true;
}

bool App::OpenOverlay(int firstIndex) {
    for (int i = firstIndex; i < kOverlayConfigCount; ++i)
        if (CreateOverlayWindow(i)) return true;
    return false;
}

void App::ShowOverlayFatal(const std::wstring& reason) {
    Log(L"FATAL: %ls", reason.c_str());
    std::wstring text = reason;
    if (!lastOverlayError_.empty()) text += L"\n\nLast error: " + lastOverlayError_;
    text += L"\n\nThe overlay cannot run safely without capture exclusion (it would capture and "
            L"re-simulate its own output).\n\nA diagnostic log was written to:\n" + LogPath();
    MessageBoxW(nullptr, text.c_str(), kAppName, MB_ICONERROR | MB_SETFOREGROUND);
}

void App::AdvanceOverlayConfig(const std::wstring& reason, bool captureLeak) {
    const int failed = configIndex_;
    Log(L"overlay config %d rejected: %ls", failed, reason.c_str());
    if (!paused_) SuspendGraphics();
    if (overlay_) { DestroyWindow(overlay_); overlay_ = nullptr; }
    bool ok = OpenOverlay(failed + 1);
    if (!ok && !captureLeak) {
        // Only click-through failed; the old window was otherwise fine - keep it.
        ok = CreateOverlayWindow(failed);
        if (ok) Balloon(kAppName, L"The overlay may intercept mouse clicks on this system. Use the hotkeys "
                                  L"(Ctrl+Alt+Shift+H hides it).", true);
    }
    if (!ok) {
        ShowOverlayFatal(captureLeak ? L"Every overlay window configuration was visible to screen capture."
                                     : L"No usable overlay window configuration was found.");
        Quit();
        return;
    }
    if (!paused_) {
        ShowWindow(overlay_, SW_SHOWNOACTIVATE);
        probeRequested_ = true;
        clickTestDone_ = false;
        SetTimer(controller_, TIMER_CLICKTEST, 1500, nullptr);
        ResumeGraphics();
    }
}

void App::EnumerateMonitors() {
    monitors_.clear();
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<MonitorEntry>*>(lp);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(h, &mi)) {
            MonitorEntry e;
            e.handle = h;
            e.rect = mi.rcMonitor;
            e.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            e.device = mi.szDevice;
            list->push_back(e);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&monitors_));
    std::stable_sort(monitors_.begin(), monitors_.end(), [](const MonitorEntry& a, const MonitorEntry& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.rect.left != b.rect.left) return a.rect.left < b.rect.left;
        return a.rect.top < b.rect.top;
    });
}

void App::PositionOverlay() {
    if (monitors_.empty()) EnumerateMonitors();
    if (monitors_.empty()) return;
    MonitorEntry m;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shared_.s.monitor >= int(monitors_.size())) shared_.s.monitor = 0;
        m = monitors_[shared_.s.monitor];
        shared_.monitor = m.handle;
        shared_.monitorRect = m.rect;
        version_++;
    }
    SetWindowPos(overlay_, HWND_TOPMOST, m.rect.left, m.rect.top, m.rect.right - m.rect.left,
                 m.rect.bottom - m.rect.top, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void App::RegisterHotkeys() {
    std::wstring modsText;
    UINT mods = ParseModifiers(shared_.s.hotkeyModifiers, &modsText);
    failedHotkeys_.clear();
    for (const Hotkey& h : kHotkeys) {
        if (!RegisterHotKey(controller_, h.id, mods | (h.repeat ? 0 : MOD_NOREPEAT), h.vk))
            failedHotkeys_.push_back(modsText + L"+" + h.key);
    }
    for (int m = 0; m < int(Mode::Count); ++m) {
        if (!RegisterHotKey(controller_, HK_MODE0 + m, mods | MOD_NOREPEAT, '0' + m))
            failedHotkeys_.push_back(modsText + L"+" + std::to_wstring(m));
    }
}

void App::UnregisterHotkeys() {
    for (const Hotkey& h : kHotkeys) UnregisterHotKey(controller_, h.id);
    for (int m = 0; m < int(Mode::Count); ++m) UnregisterHotKey(controller_, HK_MODE0 + m);
}

void App::AddTrayIcon() {
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = controller_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = iconSmall_;
    wcsncpy_s(nid.szTip, kAppName, _TRUNCATE);
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

void App::RemoveTrayIcon() {
    if (!trayAdded_) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = controller_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    trayAdded_ = false;
}

void App::Balloon(const std::wstring& title, const std::wstring& text, bool error) {
    if (!trayAdded_) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = controller_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = (error ? NIIF_WARNING : NIIF_INFO) | NIIF_RESPECT_QUIET_TIME;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

template <class F>
void App::Mutate(F&& f, const std::wstring& toast) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        f(shared_);
        if (!toast.empty()) {
            shared_.toast = toast;
            shared_.toastUntil = Now() + 1600;
        }
        version_++;
    }
    SetEvent(wakeEvent_);
    SetTimer(controller_, TIMER_SAVE, 1500, nullptr);   // debounced save
}

std::wstring App::CurrentDescription() {
    // caller may or may not hold the lock; read a copy of the three fields atomically enough for UI text
    return DescribeMode(shared_.s.mode, shared_.s.model, shared_.s.severity);
}

void App::SetMode(Mode m) {
    std::wstring text = DescribeMode(m, shared_.s.model, shared_.s.severity);
    Mutate([&](Shared& st) { st.s.mode = m; }, text);
}

void App::SetPaused(bool paused) {
    if (paused == paused_) return;
    paused_ = paused;
    if (paused) {
        SuspendGraphics();           // releases GPU + duplication: zero cost while hidden
        ShowWindow(overlay_, SW_HIDE);
    } else {
        EnumerateMonitors();      // displays may have changed while hidden
        PositionOverlay();
        ShowWindow(overlay_, SW_SHOWNOACTIVATE);
        Mutate([](Shared&) {}, L"Simulation resumed");
        ResumeGraphics();
    }
}

void App::SuspendGraphics() {
    ResetEvent(releasedEvent_);
    releaseRequested_ = true;
    SetEvent(wakeEvent_);
    WaitForSingleObject(releasedEvent_, 3000);
}

void App::ResumeGraphics() {
    releaseRequested_ = false;
    reinitRequested_ = true;
    SetEvent(wakeEvent_);
}

void App::SwitchMonitor(int index) {
    EnumerateMonitors();
    if (monitors_.empty()) return;
    index = ((index % int(monitors_.size())) + int(monitors_.size())) % int(monitors_.size());
    if (!paused_) SuspendGraphics();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shared_.s.monitor = index;
    }
    PositionOverlay();
    std::wstring t = L"Monitor " + std::to_wstring(index + 1) + L" of " + std::to_wstring(monitors_.size());
    Mutate([](Shared&) {}, t);
    if (!paused_) ResumeGraphics();
}

void App::ClickThroughSelfTest() {
    // If the window under the overlay's centre is the overlay itself, clicks are
    // not passing through: move on to the next window configuration.
    if (clickTestDone_ || paused_ || !overlay_ || !IsWindowVisible(overlay_)) return;
    clickTestDone_ = true;
    RECT r;
    GetWindowRect(overlay_, &r);
    POINT c{ (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
    if (WindowFromPoint(c) != overlay_) {
        Log(L"click-through self-test passed (config %d)", configIndex_);
        return;
    }
    AdvanceOverlayConfig(L"click-through self-test failed", false);
}

void App::Quit() { PostQuitMessage(0); }

void App::OnHotkey(int id) {
    Shared s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = shared_;
    }
    const int nModes = int(Mode::Count);
    if (id >= HK_MODE0 && id < HK_MODE0 + nModes) { SetMode(Mode(id - HK_MODE0)); return; }

    switch (id) {
    case HK_NEXT: SetMode(Mode((int(s.s.mode) + 1) % nModes)); break;
    case HK_PREV: SetMode(Mode((int(s.s.mode) + nModes - 1) % nModes)); break;
    case HK_VIEW: {
        Layout l = Layout((int(s.s.layout) + 1) % int(Layout::Count));
        Mutate([&](Shared& st) { st.s.layout = l; }, std::wstring(L"View: ") + LayoutName(l));
        break;
    }
    case HK_DIV_LEFT:
    case HK_DIV_RIGHT: {
        float d = std::clamp(s.s.divider + (id == HK_DIV_LEFT ? -0.025f : 0.025f), 0.02f, 0.98f);
        Mutate([&](Shared& st) {
            st.s.divider = d;
            st.s.followMouse = false;
            if (st.s.layout != Layout::Wipe) st.s.layout = Layout::Wipe;
        });
        break;
    }
    case HK_FOLLOW: {
        bool f = !s.s.followMouse;
        Mutate([&](Shared& st) {
            st.s.followMouse = f;
            if (f) st.s.layout = Layout::Wipe;
        }, f ? L"Wipe divider follows the mouse" : L"Wipe divider fixed");
        break;
    }
    case HK_SEV_UP:
    case HK_SEV_DOWN: {
        float v = std::round((s.s.severity + (id == HK_SEV_UP ? 0.1f : -0.1f)) * 10.0f) / 10.0f;
        v = std::clamp(v, 0.0f, 1.0f);
        Mode m = s.s.mode;
        if (!ModeUsesSeverity(m)) {   // jump to the anomalous counterpart so the key does something visible
            if (m == Mode::Protanopia) m = Mode::Protanomaly;
            else if (m == Mode::Tritanopia) m = Mode::Tritanomaly;
            else m = Mode::Deuteranomaly;
        }
        Mutate([&](Shared& st) { st.s.severity = v; st.s.mode = m; }, DescribeMode(m, s.s.model, v));
        break;
    }
    case HK_MODEL: {
        DichromatModel md = DichromatModel((int(s.s.model) + 1) % int(DichromatModel::Count));
        std::wstring t = std::wstring(L"Dichromacy model: ") + ModelName(md);
        if (md == DichromatModel::Vienot1999) t += L" (tritanopia uses Brettel 1997)";
        Mutate([&](Shared& st) { st.s.model = md; }, t);
        break;
    }
    case HK_PAUSE: SetPaused(!paused_); break;
    case HK_MONITOR: SwitchMonitor(s.s.monitor + 1); break;
    case HK_LABELS: {
        bool on = !s.s.labels;
        Mutate([&](Shared& st) { st.s.labels = on; }, on ? L"Labels on" : L"Labels off");
        break;
    }
    case HK_SHOT:
        if (paused_) SetPaused(false);
        screenshotRequested_ = true;
        SetEvent(wakeEvent_);
        break;
    case HK_HELP:
        Mutate([&](Shared& st) {
            bool visible = st.helpPinned || Now() < st.helpUntil;
            st.helpPinned = !visible;
            st.helpUntil = 0;
        });
        break;
    case HK_QUIT: Quit(); break;
    }
}

void App::ShowTrayMenu() {
    Shared s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = shared_;
    }
    EnumerateMonitors();
    const std::wstring& mk = s.modsText;
    auto item = [](HMENU m, UINT id, const std::wstring& text, bool checked, bool radio = false, bool enabled = true) {
        MENUITEMINFOW mi{ sizeof(mi) };
        mi.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE | MIIM_FTYPE;
        mi.fType = MFT_STRING | (radio ? MFT_RADIOCHECK : 0);
        mi.fState = (checked ? MFS_CHECKED : 0) | (enabled ? 0 : MFS_DISABLED);
        mi.wID = id;
        mi.dwTypeData = const_cast<wchar_t*>(text.c_str());
        InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mi);
    };
    auto sub = [](HMENU parent, HMENU child, const wchar_t* text) {
        AppendMenuW(parent, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(child), text);
    };

    HMENU menu = CreatePopupMenu();
    HMENU modeMenu = CreatePopupMenu();
    for (int m = 0; m < int(Mode::Count); ++m)
        item(modeMenu, ID_MODE + m, std::wstring(ModeName(Mode(m))) + L"\t" + mk + L"+" + std::to_wstring(m),
             int(s.s.mode) == m, true);
    HMENU layoutMenu = CreatePopupMenu();
    for (int l = 0; l < int(Layout::Count); ++l)
        item(layoutMenu, ID_LAYOUT + l, LayoutName(Layout(l)), int(s.s.layout) == l, true);
    AppendMenuW(layoutMenu, MF_SEPARATOR, 0, nullptr);
    item(layoutMenu, ID_FOLLOW, L"Wipe divider follows mouse\t" + mk + L"+D", s.s.followMouse);
    HMENU sevMenu = CreatePopupMenu();
    for (int i = 1; i <= 10; ++i)
        item(sevMenu, ID_SEVERITY + i, std::to_wstring(i * 10) + L"%" + (i == 10 ? L" (≈ dichromacy)" : L""),
             std::lround(s.s.severity * 10) == i, true);
    HMENU modelMenu = CreatePopupMenu();
    for (int i = 0; i < int(DichromatModel::Count); ++i) {
        std::wstring t = ModelName(DichromatModel(i));
        if (i == 0) t += L"  (recommended)";
        if (i == 1) t += L"  (protan/deutan only)";
        item(modelMenu, ID_MODEL + i, t, int(s.s.model) == i, true);
    }
    HMENU trMenu = CreatePopupMenu();
    for (int i = 0; i < int(Transfer::Count); ++i)
        item(trMenu, ID_TRANSFER + i, TransferName(Transfer(i)), int(s.s.transfer) == i, true);
    HMENU monMenu = CreatePopupMenu();
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const RECT& r = monitors_[i].rect;
        std::wstring t = L"Monitor " + std::to_wstring(i + 1) + L"  (" + std::to_wstring(r.right - r.left) + L"×" +
                         std::to_wstring(r.bottom - r.top) + (monitors_[i].primary ? L", primary)" : L")");
        item(monMenu, ID_MONITOR + UINT(i), t, int(i) == s.s.monitor, true);
    }

    sub(menu, modeMenu, L"Simulation");
    sub(menu, layoutMenu, L"View");
    sub(menu, sevMenu, L"Anomalous trichromacy severity");
    sub(menu, modelMenu, L"Dichromacy model");
    sub(menu, trMenu, L"Display transfer function");
    sub(menu, monMenu, L"Monitor");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(menu, ID_LABELS, L"Show labels\t" + mk + L"+L", s.s.labels);
    item(menu, ID_PAUSE, L"Hide overlay (pause)\t" + mk + L"+H", paused_);
    item(menu, ID_SHOT, L"Save simulated screenshot\t" + mk + L"+P", false);
    item(menu, ID_OPEN_SHOTS, L"Open screenshots folder", false);
    item(menu, ID_HELP, L"Show hotkeys\t" + mk + L"+F1", false);
    item(menu, ID_OPEN_SETTINGS, L"Edit settings file", false);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(menu, ID_ABOUT, L"About / references", false);
    item(menu, ID_EXIT, L"Exit\t" + mk + L"+Q", false);

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(controller_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, controller_, nullptr);
    PostMessageW(controller_, WM_NULL, 0, 0);
    DestroyMenu(menu);   // destroys submenus too
    if (cmd) OnCommand(cmd);
}

void App::OnCommand(UINT id) {
    Shared s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = shared_;
    }
    if (id >= ID_MODE && id < ID_MODE + UINT(Mode::Count)) { SetMode(Mode(id - ID_MODE)); return; }
    if (id >= ID_LAYOUT && id < ID_LAYOUT + UINT(Layout::Count)) {
        Layout l = Layout(id - ID_LAYOUT);
        Mutate([&](Shared& st) { st.s.layout = l; }, std::wstring(L"View: ") + LayoutName(l));
        return;
    }
    if (id >= ID_SEVERITY && id <= ID_SEVERITY + 10) {
        float v = float(id - ID_SEVERITY) / 10.0f;
        Mode m = ModeUsesSeverity(s.s.mode) ? s.s.mode : Mode::Deuteranomaly;
        Mutate([&](Shared& st) { st.s.severity = v; st.s.mode = m; }, DescribeMode(m, s.s.model, v));
        return;
    }
    if (id >= ID_MODEL && id < ID_MODEL + UINT(DichromatModel::Count)) {
        DichromatModel md = DichromatModel(id - ID_MODEL);
        Mutate([&](Shared& st) { st.s.model = md; }, std::wstring(L"Dichromacy model: ") + ModelName(md));
        return;
    }
    if (id >= ID_TRANSFER && id < ID_TRANSFER + UINT(Transfer::Count)) {
        Transfer t = Transfer(id - ID_TRANSFER);
        Mutate([&](Shared& st) { st.s.transfer = t; }, std::wstring(L"Transfer: ") + TransferName(t));
        return;
    }
    if (id >= ID_MONITOR && id < ID_MONITOR + 64) { SwitchMonitor(int(id - ID_MONITOR)); return; }

    switch (id) {
    case ID_LABELS: OnHotkey(HK_LABELS); break;
    case ID_FOLLOW: OnHotkey(HK_FOLLOW); break;
    case ID_PAUSE: OnHotkey(HK_PAUSE); break;
    case ID_SHOT: OnHotkey(HK_SHOT); break;
    case ID_HELP:
        Mutate([](Shared& st) { st.helpPinned = false; st.helpUntil = Now() + 15000; });
        break;
    case ID_OPEN_SHOTS:
        ShellExecuteW(nullptr, L"open", ScreenshotFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_OPEN_SETTINGS: {
        { std::lock_guard<std::mutex> lock(mutex_); shared_.s.Save(); }
        std::wstring p = Settings::Path();
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + p + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        Balloon(kAppName, L"Restart the overlay after editing HotkeyModifiers or Presenter.");
        break;
    }
    case ID_ABOUT:
        MessageBoxW(nullptr,
            L"CVD Simulator Overlay\n"
            L"Real-time simulation of colour vision deficiencies over any window.\n\n"
            L"All operations are performed in linear sRGB on the GPU.\n\n"
            L"Dichromacy (protanopia, deuteranopia, tritanopia):\n"
            L"  Brettel, Viénot & Mollon (1997) JOSA A 14(10):2647–2655\n"
            L"  Viénot, Brettel & Mollon (1999) Color Res. Appl. 24(4):243–252\n"
            L"Anomalous trichromacy (severity):\n"
            L"  Machado, Oliveira & Fernandes (2009) IEEE TVCG 15(6):1291–1298\n"
            L"Cone fundamentals: Smith & Pokorny (1975), Judd–Vos XYZ\n"
            L"Achromatopsia (rod monochromacy): CIE 1951 scotopic V′(λ)\n"
            L"  Hess, Mullen, Sharpe & Zrenner (1989) J. Physiol. 417:123\n"
            L"Blue-cone monochromacy: Smith & Pokorny S-cone fundamental\n\n"
            L"See README.md for the full derivation and limitations.",
            kAppName, MB_ICONINFORMATION | MB_SETFOREGROUND);
        break;
    case ID_EXIT: Quit(); break;
    }
}

LRESULT CALLBACK App::ControllerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app) return g_app->HandleController(h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT App::HandleController(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {   // Explorer restarted
        trayAdded_ = false;
        AddTrayIcon();
        return 0;
    }
    switch (msg) {
    case WM_HOTKEY:
        OnHotkey(int(wp));
        return 0;
    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_CONTEXTMENU:      // NOTIFYICON_VERSION_4: right click / Shift+F10
        case NIN_SELECT:          // left click
        case NIN_KEYSELECT:
            ShowTrayMenu();
            break;
        }
        return 0;
    case WM_PROBE_RESULT:
        if (wp) {
            Log(L"capture-exclusion probe passed (config %d: %ls)", configIndex_, kOverlayConfigs[configIndex_].name);
            std::lock_guard<std::mutex> lock(mutex_);
            if (shared_.s.overlayConfig != configIndex_) {
                shared_.s.overlayConfig = configIndex_;
                shared_.s.Save();
            }
        } else {
            AdvanceOverlayConfig(L"capture probe: the overlay is visible to Desktop Duplication", true);
        }
        return 0;
    case WM_RENDER_NOTIFY: {
        std::wstring* text = reinterpret_cast<std::wstring*>(lp);
        if (text) {
            if (wp == NOTIFY_SCREENSHOT) Balloon(L"Screenshot saved", *text);
            else Balloon(kAppName, *text, wp == NOTIFY_ERROR);
            delete text;
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == TIMER_TOPMOST) {
            if (overlay_ && !paused_)
                SetWindowPos(overlay_, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        } else if (wp == TIMER_SAVE) {
            KillTimer(h, TIMER_SAVE);
            std::lock_guard<std::mutex> lock(mutex_);
            shared_.s.firstRun = false;
            shared_.s.Save();
        } else if (wp == TIMER_CLICKTEST) {
            KillTimer(h, TIMER_CLICKTEST);
            ClickThroughSelfTest();
        }
        return 0;
    case WM_DISPLAYCHANGE:   // resolution / orientation / monitor added or removed
        if (!paused_) {
            SuspendGraphics();
            EnumerateMonitors();
            PositionOverlay();
            ResumeGraphics();
        }
        return 0;
    case WM_ENDSESSION:
        if (wp) {
            std::lock_guard<std::mutex> lock(mutex_);
            shared_.s.firstRun = false;
            shared_.s.Save();
        }
        return 0;
    case WM_DESTROY:
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK App::OverlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    // No WM_NCHITTEST override: HTTRANSPARENT only affects windows of the same
    // thread.  Click-through comes from WS_EX_LAYERED | WS_EX_TRANSPARENT.
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); return 0;
    case WM_DPICHANGED: return 0;   // we always cover the whole monitor in physical pixels
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ============================================================================
// Render thread
// ============================================================================
void App::Notify(NotifyKind kind, const std::wstring& text) {
    PostMessageW(controller_, WM_RENDER_NOTIFY, kind, reinterpret_cast<LPARAM>(new std::wstring(text)));
}

bool App::InitGraphics(std::wstring* error, HRESULT* hrOut) {
    HMONITOR target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        target = shared_.monitor;
    }
    *hrOut = S_OK;

    // Find the adapter that drives this monitor: Desktop Duplication must run on it.
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { *hrOut = hr; *error = L"CreateDXGIFactory1 failed."; return false; }
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    for (UINT a = 0; !output; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            out->GetDesc(&od);
            if (od.Monitor == target) { adapter = ad; output = out; break; }
        }
    }
    if (!output) { *error = L"The selected monitor was not found on any graphics adapter."; *hrOut = E_FAIL; return false; }

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                         D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    ComPtr<ID3D11DeviceContext> ctx;
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &device_, nullptr, &ctx);
    if (FAILED(hr)) { *hrOut = hr; *error = L"Direct3D 11 device creation failed."; return false; }

    hr = capture_.Init(device_.Get(), output.Get());
    if (FAILED(hr)) {
        *hrOut = hr;
        if (hr == DXGI_ERROR_UNSUPPORTED)
            *error = L"Desktop Duplication is not supported on this adapter (hybrid-GPU laptop? "
                     L"Run the overlay on the integrated GPU in Windows Graphics settings).";
        else if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE)
            *error = L"Too many applications are capturing this monitor right now.";
        else
            *error = L"Desktop Duplication could not start yet; retrying.";
        device_.Reset();
        return false;
    }

    RECT rc{};
    GetClientRect(overlay_, &rc);
    UINT w = UINT(std::max<LONG>(1, rc.right - rc.left));
    UINT h = UINT(std::max<LONG>(1, rc.bottom - rc.top));
    if (!renderer_.Init(device_.Get(), overlay_, w, h, Presenter(presenter_.load()), shaderSource_, error)) {
        capture_.Release();
        device_.Reset();
        *hrOut = E_FAIL;
        return false;
    }
    labels_.SetDevice(device_.Get());
    gfxUp_ = true;
    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    Log(L"graphics ready: %ls, overlay %ux%u, rotation %d, presenter %ls", ad.Description, w, h,
        int(capture_.Rotation()),
        Presenter(presenter_.load()) == Presenter::DirectComposition ? L"composition" : L"redirected");
    return true;
}

void App::TeardownGraphics() {
    probeTex_ = LabelTexture{};
    labels_.Clear();
    renderer_.Shutdown();
    capture_.Release();
    device_.Reset();
    gfxUp_ = false;
}

void App::StartProbe() {
    // A pseudo-random 6x6 patch; no desktop will contain it by chance.
    uint32_t seed = static_cast<uint32_t>(Now()) * 2654435761u + 12345u;
    for (unsigned int& px : probePixels_) {
        unsigned int c[3];
        for (unsigned int& v : c) {
            seed = seed * 1664525u + 1013904223u;
            v = 40u + (seed >> 24) % 176u;   // 40..215: survives any re-encoding
        }
        px = 0xFF000000u | (c[0] << 16) | (c[1] << 8) | c[2];
    }
    probeTex_ = LabelTexture{};
    probeActive_ = CreatePixelTexture(device_.Get(), kProbeSize, kProbeSize, probePixels_, &probeTex_);
    probePresents_ = 0;
    probeStart_ = Now();
    Log(L"capture probe %ls (config %d)", probeActive_ ? L"started" : L"could not start", configIndex_);
}

bool App::ProbeLeaked(int rotation, int W, int H) {
    ID3D11Texture2D* src = capture_.IncomingTexture();
    if (!src || !device_) return false;
    const int texW = int(capture_.TexWidth()), texH = int(capture_.TexHeight());
    POINT tex[kProbeSize * kProbeSize];
    LONG minX = LONG_MAX, minY = LONG_MAX, maxX = LONG_MIN, maxY = LONG_MIN;
    for (int y = 0; y < kProbeSize; ++y)
        for (int x = 0; x < kProbeSize; ++x) {
            POINT t = ToTexelCPU(x, y, W, H, texW, texH, rotation);
            tex[y * kProbeSize + x] = t;
            minX = std::min(minX, t.x); maxX = std::max(maxX, t.x);
            minY = std::min(minY, t.y); maxY = std::max(maxY, t.y);
        }
    D3D11_TEXTURE2D_DESC td{};
    src->GetDesc(&td);
    td.Width = UINT(maxX - minX + 1);
    td.Height = UINT(maxY - minY + 1);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging))) return false;
    ComPtr<ID3D11DeviceContext> ctx;
    device_->GetImmediateContext(&ctx);
    D3D11_BOX box{ UINT(minX), UINT(minY), 0, UINT(maxX + 1), UINT(maxY + 1), 1 };
    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    int matches = 0;
    for (int i = 0; i < kProbeSize * kProbeSize; ++i) {
        const uint8_t* p = static_cast<const uint8_t*>(m.pData) + size_t(tex[i].y - minY) * m.RowPitch +
                           size_t(tex[i].x - minX) * 4;
        const unsigned int want = probePixels_[i];
        const int db = std::abs(int(p[0]) - int(want & 0xFF));
        const int dg = std::abs(int(p[1]) - int((want >> 8) & 0xFF));
        const int dr = std::abs(int(p[2]) - int((want >> 16) & 0xFF));
        if (std::max({ db, dg, dr }) <= 6) ++matches;
    }
    ctx->Unmap(staging.Get(), 0);
    return matches >= (kProbeSize * kProbeSize * 3) / 4;
}

void App::BuildLabels(const Shared& st, int W, int H, int divider, float scale, ULONGLONG now,
                      bool forScreenshot, std::vector<LabelDraw>* out) {
    out->clear();
    auto px = [&](float v) { return std::max(1, int(std::lround(v * scale))); };
    LabelStyle small;
    small.pixelHeight = px(14.0f);
    small.padding = px(7.0f);
    const int m = px(12.0f);

    auto place = [&](const std::wstring& text, const LabelStyle& style, int x, int y, float opacity, int align /*0 L,1 R,2 C*/) {
        const LabelTexture* t = labels_.Get(text, style);
        if (!t) return;
        if (align == 1) x -= t->width;
        if (align == 2) x -= t->width / 2;
        x = std::clamp(x, 0, std::max(0, W - t->width));
        y = std::clamp(y, 0, std::max(0, H - t->height));
        out->push_back({ t, x, y, opacity });
    };

    if (st.s.labels) {
        const Mode mode = st.s.mode;
        const std::wstring desc = DescribeMode(mode, st.s.model, st.s.severity);
        const std::wstring orig = L"Original";
        auto dichro = [&](Mode d) { return DescribeMode(d, st.s.model, st.s.severity); };
        switch (st.s.layout) {
        case Layout::Full:
            place(desc, small, m, m, 1.0f, 0);
            break;
        case Layout::Wipe:
            place(orig, small, divider - m, m, 1.0f, 1);
            place(desc, small, divider + m, m, 1.0f, 0);
            break;
        case Layout::SideBySide:
            place(orig, small, m, m, 1.0f, 0);
            place(desc + L"  (clone of left half)", small, W / 2 + m, m, 1.0f, 0);
            break;
        case Layout::QuadClone:
        case Layout::QuadScaled:
            place(orig, small, m, m, 1.0f, 0);
            place(dichro(Mode::Protanopia), small, W / 2 + m, m, 1.0f, 0);
            place(dichro(Mode::Deuteranopia), small, m, H / 2 + m, 1.0f, 0);
            place(dichro(Mode::Tritanopia), small, W / 2 + m, H / 2 + m, 1.0f, 0);
            break;
        default: break;
        }
    }
    if (forScreenshot) return;

    if (st.helpPinned || now < st.helpUntil) {
        const std::wstring& k = st.modsText;
        std::wstring help =
            L"CVD Simulator — global hotkeys (" + k + L" + key)\n\n"
            L"  C / Z         next / previous simulation\n"
            L"  0 … 8         0 Normal   1 Protanopia   2 Deuteranopia   3 Tritanopia\n"
            L"                4 Achromatopsia   5 Protanomaly   6 Deuteranomaly\n"
            L"                7 Tritanomaly   8 Blue-cone monochromacy\n"
            L"  V             view: full / wipe / side-by-side / quad clone / quad 50%\n"
            L"  , and .       move wipe divider          D   divider follows mouse\n"
            L"  PgUp / PgDn   anomalous trichromacy severity ± 10 %\n"
            L"  B             dichromacy model: Brettel 1997 / Viénot 1999 / Machado 2009\n"
            L"  P             save simulated screenshot (Pictures\\CVD Simulator)\n"
            L"  H hide / show   M next monitor   L labels   F1 this help   Q quit\n\n"
            L"The overlay is click-through: keep working in the app underneath.\n"
            L"Right-click the tray icon for all options.";
        LabelStyle hs;
        hs.pixelHeight = px(15.0f);
        hs.bold = false;
        hs.monospace = true;
        hs.backgroundAlpha = 0.86f;
        hs.padding = px(18.0f);
        const LabelTexture* t = labels_.Get(help, hs);
        if (t) out->push_back({ t, (W - t->width) / 2, (H - t->height) / 2, 1.0f });
    }
    if (now < st.toastUntil && !st.toast.empty()) {
        LabelStyle ts;
        ts.pixelHeight = px(24.0f);
        ts.padding = px(14.0f);
        ts.backgroundAlpha = 0.8f;
        float remaining = float(st.toastUntil - now);
        float opacity = std::clamp(remaining / 350.0f, 0.0f, 1.0f);
        place(st.toast, ts, W / 2, H / 8, opacity, 2);
    }
}

void App::RenderThread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // WIC for screenshots
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    uint64_t drawnVersion = 0;
    int lastDivider = -1;
    bool lastToast = false, lastHelp = false, toastFading = false;
    ULONGLONG retryAt = 0;
    std::wstring lastError;
    bool forceRedraw = true;

    while (!quit_) {
        if (releaseRequested_) {
            if (gfxUp_) TeardownGraphics();
            SetEvent(releasedEvent_);
            WaitForSingleObject(wakeEvent_, 200);
            continue;
        }
        if (reinitRequested_.exchange(false) && gfxUp_) TeardownGraphics();
        if (!gfxUp_) {
            if (Now() < retryAt) { WaitForSingleObject(wakeEvent_, 50); continue; }
            std::wstring err;
            HRESULT hr = S_OK;
            if (!InitGraphics(&err, &hr)) {
                TeardownGraphics();
                if (err != lastError) Log(L"graphics init failed: %ls (HRESULT 0x%08lX)", err.c_str(), static_cast<unsigned long>(hr));
                // E_ACCESSDENIED: secure desktop (UAC / lock screen) - silent retry
                if (hr != E_ACCESSDENIED && err != lastError) Notify(NOTIFY_ERROR, err);
                lastError = err;
                retryAt = Now() + 1000;
                continue;
            }
            lastError.clear();
            forceRedraw = true;
            if (probeRequested_.exchange(false) || probeActive_) StartProbe();
        }

        Shared st;
        uint64_t ver;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            st = shared_;
            ver = version_.load();
        }
        const bool followWipe = st.s.layout == Layout::Wipe && st.s.followMouse;
        const ULONGLONG nowBefore = Now();
        const bool animating = toastFading || (nowBefore < st.toastUntil);
        const unsigned timeout = (followWipe || animating) ? 8u : 16u;

        DesktopCapture::Result r = capture_.Acquire(timeout);
        if (r == DesktopCapture::Result::Lost || r == DesktopCapture::Result::DeviceLost) {
            TeardownGraphics();     // mode change, secure desktop, driver update...
            retryAt = Now() + 150;
            continue;
        }
        // Capture-exclusion probe: once our patch has been presented, it must never
        // show up in what Desktop Duplication returns.
        if (probeActive_ && probePresents_ > 0) {
            if (r == DesktopCapture::Result::NewFrame) {
                const int rot = st.s.rotationOverride > 0 ? st.s.rotationOverride : int(capture_.Rotation());
                if (ProbeLeaked(rot, int(renderer_.Width()), int(renderer_.Height()))) {
                    probeActive_ = false;
                    Log(L"capture probe: overlay pixels found in the captured desktop");
                    PostMessageW(controller_, WM_PROBE_RESULT, 0, 0);
                }
            }
            if (probeActive_ && Now() - probeStart_ > 2000) {
                probeActive_ = false;
                forceRedraw = true;   // remove the patch
                PostMessageW(controller_, WM_PROBE_RESULT, 1, 0);
            }
        }
        if (r == DesktopCapture::Result::NewFrame) {
            // Drop frames identical to the one on screen (see PSDiff in shaders.hlsl).
            if (!capture_.HasImage() ||
                renderer_.FramesDiffer(capture_.IncomingSRV(), capture_.SRV(), capture_.TexWidth(), capture_.TexHeight())) {
                capture_.Commit();
            } else {
                capture_.Discard();
                r = DesktopCapture::Result::NoChange;
            }
        }
        if (!capture_.HasImage()) continue;

        const int W = int(renderer_.Width());
        const int H = int(renderer_.Height());
        const ULONGLONG now = Now();
        int divider = int(std::lround(st.s.divider * W));
        if (followWipe) {
            POINT cp;
            if (GetCursorPos(&cp)) divider = std::clamp(int(cp.x - st.monitorRect.left), 0, W);
        }
        const bool toastVisible = now < st.toastUntil;
        const bool helpVisible = st.helpPinned || now < st.helpUntil;
        toastFading = toastVisible && (st.toastUntil - now) < 400;

        const bool dirty = forceRedraw || r == DesktopCapture::Result::NewFrame || ver != drawnVersion ||
                           divider != lastDivider || toastVisible != lastToast || helpVisible != lastHelp ||
                           toastFading || (probeActive_ && probePresents_ == 0);
        const bool wantShot = screenshotRequested_.load();
        if (!dirty && !wantShot) continue;

        // ---- constants: one operator per layout region ----
        SimConstants sc{};
        Operator ops[4];
        switch (st.s.layout) {
        case Layout::Full:
            ops[0] = BuildOperator(st.s.mode, st.s.model, st.s.severity);
            ops[1] = ops[2] = ops[3] = ops[0];
            break;
        case Layout::Wipe:
        case Layout::SideBySide:
            ops[0] = IdentityOperator();
            ops[1] = BuildOperator(st.s.mode, st.s.model, st.s.severity);
            ops[2] = ops[3] = ops[1];
            break;
        default:   // quads
            ops[0] = IdentityOperator();
            ops[1] = BuildOperator(Mode::Protanopia, st.s.model, 1.0f);
            ops[2] = BuildOperator(Mode::Deuteranopia, st.s.model, 1.0f);
            ops[3] = BuildOperator(Mode::Tritanopia, st.s.model, 1.0f);
            break;
        }
        for (int reg = 0; reg < 4; ++reg) {
            for (int row = 0; row < 3; ++row)
                for (int c = 0; c < 3; ++c) {
                    sc.rowsA[reg * 3 + row][c] = ops[reg].A[row][c];
                    sc.rowsB[reg * 3 + row][c] = ops[reg].B[row][c];
                }
            for (int c = 0; c < 3; ++c) sc.normal[reg][c] = ops[reg].n[c];
        }
        sc.layout = int(st.s.layout);
        sc.divider = divider;
        sc.rotation = st.s.rotationOverride > 0 ? st.s.rotationOverride : int(capture_.Rotation());
        sc.transfer = int(st.s.transfer);
        sc.outW = W;
        sc.outH = H;
        sc.texW = int(capture_.TexWidth());
        sc.texH = int(capture_.TexHeight());

        const float scale = float(GetDpiForWindow(overlay_)) / 96.0f;
        std::vector<LabelDraw> labelList;

        if (wantShot) {
            screenshotRequested_ = false;
            BuildLabels(st, W, H, divider, scale > 0 ? scale : 1.0f, now, true, &labelList);
            SYSTEMTIME t;
            GetLocalTime(&t);
            wchar_t name[160];
            swprintf(name, 160, L"\\CVD_%ls_%04d%02d%02d_%02d%02d%02d.png",
                     st.s.layout == Layout::Full || st.s.layout == Layout::Wipe || st.s.layout == Layout::SideBySide
                         ? ModeFileTag(st.s.mode) : L"quad",
                     t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            std::wstring path = ScreenshotFolder() + name;
            if (renderer_.SaveScreenshot(sc, capture_.SRV(), labelList, path)) Notify(NOTIFY_SCREENSHOT, path);
            else Notify(NOTIFY_ERROR, L"Could not save the screenshot.");
        }

        BuildLabels(st, W, H, divider, scale > 0 ? scale : 1.0f, now, false, &labelList);
        if (probeActive_ && probeTex_.srv) labelList.push_back({ &probeTex_, 0, 0, 1.0f });
        HRESULT hr = renderer_.DrawAndPresent(sc, capture_.SRV(), labelList);
        if (SUCCEEDED(hr) && probeActive_ && probeTex_.srv && probePresents_++ == 0) probeStart_ = Now();
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == E_UNEXPECTED) {
            TeardownGraphics();
            retryAt = Now() + 500;
            continue;
        }
        drawnVersion = ver;
        lastDivider = divider;
        lastToast = toastVisible;
        lastHelp = helpVisible;
        forceRedraw = false;
    }
    TeardownGraphics();
    SetEvent(releasedEvent_);
    CoUninitialize();
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    App app;
    return app.Run(inst);
}
