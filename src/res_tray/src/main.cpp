// ResonanceTray: tray icon + on-demand settings window (M1 test UI, spike S5).
// Idle = just a tray icon and a blocked message loop: no rendering, no polling.
//   ResonanceTray.exe            normal start
//   ResonanceTray.exe --open     open the window immediately
//   ResonanceTray.exe --measure  append cold-start time (ms) to %TEMP%\resonance-tray-startup.txt

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdio>
#include <cwchar>
#include <memory>
#include <string>

#include "res/device/device.hpp"
#include "settings_window.hpp"

namespace {

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_DEVICE_EVENT = WM_APP + 2;
constexpr UINT ID_OPEN = 1001;
constexpr UINT ID_EXIT = 1002;
UINT g_taskbar_created = 0; // Explorer restarted: re-add the tray icon

HWND g_msg_hwnd = nullptr;
res::tray::SharedState g_state;
std::unique_ptr<res::device::IDeviceBackend> g_backend;
std::unique_ptr<res::tray::SettingsWindow> g_window;
HINSTANCE g_inst = nullptr;
NOTIFYICONDATAW g_nid{};

std::string timestamp() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02u:%02u:%02u.%03u", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    return buf;
}

void refresh_devices() {
    auto devices = g_backend->enumerate();
    std::lock_guard lock(g_state.mutex);
    g_state.devices = std::move(devices);
    g_state.devices_dirty = true;
}

std::string name_for(const std::string& id) {
    std::lock_guard lock(g_state.mutex);
    for (const auto& d : g_state.devices)
        if (d.id == id) return d.name;
    return id.empty() ? "(none)" : id;
}

void show_menu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_OPEN, L"Open Resonance");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"Exit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK msg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_taskbar_created && msg == g_taskbar_created) {
        Shell_NotifyIconW(NIM_ADD, &g_nid);
        return 0;
    }
    switch (msg) {
    case WM_CLOSE:       // taskkill (without /F), installers and updaters ask us to quit this way
    case WM_ENDSESSION:  // sign-out / shutdown
        PostQuitMessage(0);
        return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONDBLCLK || LOWORD(lp) == WM_LBUTTONUP) g_window->open(g_inst);
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) show_menu(hwnd);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_OPEN) g_window->open(g_inst);
        if (LOWORD(wp) == ID_EXIT) PostQuitMessage(0);
        return 0;
    case WM_DEVICE_EVENT: {
        // lp owns a heap-allocated event posted from the notification thread.
        std::unique_ptr<res::device::DeviceEvent> e(reinterpret_cast<res::device::DeviceEvent*>(lp));
        const std::string before = name_for(e->device_id);
        refresh_devices();
        const std::string after = name_for(e->device_id);
        std::string line = timestamp() + "  " + res::device::to_string(e->kind) + "  " +
                           (after != e->device_id ? after : before);
        if (e->kind == res::device::EventKind::StateChanged)
            line += std::string("  -> ") + res::device::to_string(e->new_state);
        std::lock_guard lock(g_state.mutex);
        g_state.events.push_back(std::move(line));
        if (g_state.events.size() > 200) g_state.events.erase(g_state.events.begin());
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

double ms_since_process_start() {
    FILETIME created, exit_t, kernel, user, now;
    GetProcessTimes(GetCurrentProcess(), &created, &exit_t, &kernel, &user);
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER a{{created.dwLowDateTime, created.dwHighDateTime}};
    ULARGE_INTEGER b{{now.dwLowDateTime, now.dwHighDateTime}};
    return static_cast<double>(b.QuadPart - a.QuadPart) / 10000.0;
}

void write_startup_time(double ms) {
    wchar_t path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    wcscat_s(path, L"resonance-tray-startup.txt");
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") == 0 && f) {
        std::fprintf(f, "%.1f\n", ms);
        std::fclose(f);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int) {
    g_inst = inst;
    const bool open_now = cmd && std::wcsstr(cmd, L"--open");
    const bool measure = cmd && std::wcsstr(cmd, L"--measure");

    // One instance only.
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\ResonanceTray.Single");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_backend = res::device::make_platform_backend();
    if (!g_backend) {
        MessageBoxW(nullptr, L"Could not access Windows audio devices.", L"Resonance", MB_ICONERROR);
        return 1;
    }
    g_window = std::make_unique<res::tray::SettingsWindow>(g_state, *g_backend);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = msg_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"ResonanceTrayMsg";
    RegisterClassExW(&wc);
    // A hidden top-level window (not HWND_MESSAGE) so it receives the WM_CLOSE that a plain
    // `taskkill` or an installer sends, and shutdown messages. WS_EX_TOOLWINDOW keeps it off Alt+Tab.
    g_msg_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Resonance", WS_POPUP, 0, 0, 0, 0, nullptr,
                                 nullptr, inst, nullptr);
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = g_msg_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"Resonance");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    if (measure) write_startup_time(ms_since_process_start());

    refresh_devices();
    g_backend->start_watch([](const res::device::DeviceEvent& e) {
        PostMessageW(g_msg_hwnd, WM_DEVICE_EVENT, 0, reinterpret_cast<LPARAM>(new res::device::DeviceEvent(e)));
    });
    if (open_now) g_window->open(inst);

    MSG m;
    bool running = true;
    while (running) {
        if (g_window->is_open()) {
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) running = false;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (running) g_window->frame(); // vsync-paced
        } else {
            if (GetMessageW(&m, nullptr, 0, 0) <= 0) break; // idle: blocked, zero CPU
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }

    g_backend->stop_watch();
    g_window.reset();
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_backend.reset();
    CoUninitialize();
    ReleaseMutex(single);
    CloseHandle(single);
    return 0;
}
