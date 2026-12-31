#include "tray.h"

#include <shellapi.h>

#include "app_state.h"
#include "resource.h"
#include "settings.h"

namespace
{
    constexpr UINT kTrayIconId = 1;
    NOTIFYICONDATAW g_trayIcon{};
    bool g_trayBalloonShown = false;
} // namespace

// ---------------- Tray icon ----------------

// Also called when Explorer restarts (TaskbarCreated), because that drops every tray icon.
void AddTrayIcon(HWND hwnd)
{
    if (g_trayIcon.cbSize == 0)
    {
        g_trayIcon.cbSize = sizeof(g_trayIcon);
        g_trayIcon.hWnd = hwnd;
        g_trayIcon.uID = kTrayIconId;
        g_trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        g_trayIcon.uCallbackMessage = WM_TRAYICON;
        g_trayIcon.hIcon = static_cast<HICON>(LoadImageW(g_instance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        lstrcpynW(g_trayIcon.szTip, kWindowTitle, ARRAYSIZE(g_trayIcon.szTip));
        g_trayIcon.uVersion = NOTIFYICON_VERSION_4; // keyboard events and WM_CONTEXTMENU with anchor coordinates
    }
    Shell_NotifyIconW(NIM_ADD, &g_trayIcon);
    Shell_NotifyIconW(NIM_SETVERSION, &g_trayIcon);
}

void RemoveTrayIcon()
{
    Shell_NotifyIconW(NIM_DELETE, &g_trayIcon);
    if (g_trayIcon.hIcon != nullptr)
    {
        DestroyIcon(g_trayIcon.hIcon);
        g_trayIcon.hIcon = nullptr;
    }
}

void ShowTrayBalloonOnce()
{
    if (g_trayBalloonShown)
    {
        return;
    }
    g_trayBalloonShown = true;
    g_trayIcon.uFlags = NIF_INFO;
    g_trayIcon.dwInfoFlags = NIIF_INFO;
    lstrcpynW(g_trayIcon.szInfoTitle, kWindowTitle, ARRAYSIZE(g_trayIcon.szInfoTitle));
    lstrcpynW(g_trayIcon.szInfo, L"Still running in the background. Double-click the tray icon to open.",
              ARRAYSIZE(g_trayIcon.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &g_trayIcon);
    g_trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
}

void ShowTrayMenu(HWND hwnd, int x, int y)
{
    const bool active = IsActive();
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, L"&Open Minimal App Killer");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (active ? MF_CHECKED : 0), IDM_TRAY_TOGGLE, L"&Active");
    AppendMenuW(menu, MF_STRING | (IsStartupEnabled() ? MF_CHECKED : 0), IDM_TRAY_STARTUP, L"Run on &startup");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"E&xit");
    SetMenuDefaultItem(menu, IDM_TRAY_OPEN, FALSE);

    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, x, y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0); // documented fix so the menu opens reliably next time
    DestroyMenu(menu);
}
