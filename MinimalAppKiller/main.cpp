// MinimalAppKiller - lightweight tray-based GUI app that automatically
// terminates user-selected processes.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "resource.h"
#include "version.h"

#ifdef _MSC_VER
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace
{
    constexpr wchar_t kWindowClass[] = L"MinimalAppKillerWnd";
    constexpr wchar_t kWindowTitle[] = L"Minimal App Killer";
    constexpr wchar_t kMutexName[] = L"Local\\MinimalAppKillerSingleInstance";
    constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr wchar_t kRunValueName[] = L"MinimalAppKiller";
    constexpr UINT WM_TRAYICON = WM_APP + 1;
    constexpr UINT WM_KILLCOUNT = WM_APP + 2; // posted by the worker after it kills something
    constexpr UINT kTrayIconId = 1;
    constexpr unsigned int kScanIntervalMs = 1000;

    struct AppEntry
    {
        std::wstring name;
        bool enabled = true;
    };

    struct AppState
    {
        std::vector<AppEntry> apps;
        bool active = true;
    };

    // UI / shared state
    HINSTANCE g_instance = nullptr;
    HWND g_mainWindow = nullptr;
    HWND g_listView = nullptr;
    HWND g_editApp = nullptr;
    HWND g_statusLabel = nullptr;
    HWND g_stateLabel = nullptr;
    HWND g_messageLabel = nullptr;
    HWND g_toggleButton = nullptr;
    HWND g_startupCheck = nullptr;
    // Windows 11 (WinUI) surface, text and InfoBar colours; the app follows the system light/dark setting.
    struct Theme
    {
        COLORREF window, card, stroke, text, subtle, active, paused, activeBg, pausedBg;
    };
    constexpr Theme kLight{RGB(243, 243, 243), RGB(255, 255, 255), RGB(229, 229, 229), RGB(27, 27, 27),
                           RGB(96, 96, 96), RGB(15, 123, 15), RGB(157, 93, 0), RGB(223, 246, 221),
                           RGB(255, 244, 206)};
    constexpr Theme kDark{RGB(32, 32, 32), RGB(43, 43, 43), RGB(29, 29, 29), RGB(255, 255, 255),
                          RGB(200, 200, 200), RGB(108, 203, 95), RGB(252, 225, 0), RGB(57, 61, 27),
                          RGB(67, 53, 25)};
    const Theme *g_theme = &kLight;
    // Painted behind the controls by PaintBackground; LayoutControls sets them.
    RECT g_statusCard{};
    RECT g_statusDot{};
    RECT g_listCard{};
    // shortcut: sized for the primary monitor's DPI only, handle WM_DPICHANGED if mixed-DPI setups matter
    int g_dpi = 96;
    NOTIFYICONDATAW g_trayIcon{};
    UINT g_taskbarCreated = 0; // registered message Explorer broadcasts when the taskbar is (re)created
    bool g_trayBalloonShown = false;
    bool g_suppressListNotifications = false;

    AppState g_state;
    std::mutex g_stateMutex;
    std::atomic<unsigned long long> g_killCount{0};
    HANDLE g_workerStopEvent = nullptr;

    // Processes that must never be kill targets (checked when adding and when loading settings).
    // explorer.exe and taskmgr.exe are here because killing both at every sign-in locks the user out.
    const std::unordered_set<std::wstring> kProtectedProcesses = {
        L"minimalappkiller.exe", L"csrss.exe", L"wininit.exe", L"winlogon.exe",
        L"services.exe", L"lsass.exe", L"smss.exe", L"svchost.exe",
        L"dwm.exe", L"explorer.exe", L"taskmgr.exe"};

    // Scales a 96-DPI pixel measurement to the display.
    int S(int px)
    {
        return MulDiv(px, g_dpi, 96);
    }

    std::wstring Trim(const std::wstring &value)
    {
        size_t start = 0;
        while (start < value.size() && ::iswspace(value[start]))
        {
            ++start;
        }
        size_t end = value.size();
        while (end > start && ::iswspace(value[end - 1]))
        {
            --end;
        }
        return value.substr(start, end - start);
    }

    std::wstring ToLower(std::wstring value)
    {
        std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch)
                       { return static_cast<wchar_t>(::towlower(ch)); });
        return value;
    }

    std::wstring Utf8ToWide(const std::string &text)
    {
        if (text.empty())
        {
            return std::wstring();
        }
        const int needed = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        std::wstring result(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), needed);
        return result;
    }

    std::string WideToUtf8(const std::wstring &text)
    {
        if (text.empty())
        {
            return std::string();
        }
        const int needed = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
        std::string result(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), needed, nullptr, nullptr);
        return result;
    }

    // ---------------- Settings persistence ----------------

    // Empty on failure, which simply makes the file streams below fail to open.
    std::filesystem::path SettingsPath()
    {
        wchar_t appData[MAX_PATH]{};
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData)))
        {
            return {};
        }
        const std::wstring dir = std::wstring(appData) + L"\\MinimalAppKiller";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }

    void LoadSettings(AppState &state)
    {
        std::ifstream file(SettingsPath());
        std::unordered_set<std::wstring> seen;
        std::string rawLine;
        while (std::getline(file, rawLine))
        {
            std::wstring line = Trim(Utf8ToWide(rawLine));
            if (line.empty() || line[0] == L'#')
            {
                continue;
            }

            if (line.rfind(L"active=", 0) == 0)
            {
                state.active = line.substr(7) != L"0";
                continue;
            }

            if (line.rfind(L"app=", 0) == 0)
            {
                std::wstring payload = line.substr(4);
                bool enabled = true;
                const size_t sep = payload.rfind(L'|');
                if (sep != std::wstring::npos)
                {
                    enabled = payload.substr(sep + 1) != L"0";
                    payload = payload.substr(0, sep);
                }
                payload = Trim(payload);
                const std::wstring lowered = ToLower(payload);
                // The file is editable by anything running as this user, so re-apply the protection here.
                if (payload.empty() || kProtectedProcesses.count(lowered) != 0)
                {
                    continue;
                }
                if (seen.insert(lowered).second)
                {
                    state.apps.push_back({payload, enabled});
                }
            }
        }
    }

    // Writes a temp file and swaps it in, so a crash or power cut mid-write never leaves a half-written list.
    bool SaveSettings(const AppState &state)
    {
        const std::filesystem::path path = SettingsPath();
        if (path.empty())
        {
            return false;
        }
        std::filesystem::path temp = path;
        temp += L".tmp";

        std::ofstream file(temp, std::ios::trunc);
        file << "# MinimalAppKiller settings\n";
        file << "active=" << (state.active ? 1 : 0) << "\n";
        for (const AppEntry &app : state.apps)
        {
            file << "app=" << WideToUtf8(app.name) << "|" << (app.enabled ? 1 : 0) << "\n";
        }
        file.close();
        return file && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }

    // ---------------- Run-on-startup (HKCU Run key) ----------------

    bool IsStartupEnabled()
    {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        {
            return false;
        }
        const bool exists = RegQueryValueExW(key, kRunValueName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
        RegCloseKey(key);
        return exists;
    }

    void SetStartupEnabled(bool enable)
    {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        {
            return;
        }

        if (enable)
        {
            wchar_t modulePath[MAX_PATH]{};
            GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
            const std::wstring command = L"\"" + std::wstring(modulePath) + L"\" --minimized";
            RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                           reinterpret_cast<const BYTE *>(command.c_str()),
                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        }
        else
        {
            RegDeleteValueW(key, kRunValueName);
        }
        RegCloseKey(key);
    }

    // ---------------- Process scanning / killing ----------------

    std::vector<DWORD> FindTargetPids(const std::unordered_set<std::wstring> &targets)
    {
        std::vector<DWORD> pids;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            return pids;
        }

        PROCESSENTRY32W process{};
        process.dwSize = sizeof(process);
        if (Process32FirstW(snapshot, &process))
        {
            do
            {
                if (targets.count(ToLower(process.szExeFile)) != 0)
                {
                    pids.push_back(process.th32ProcessID);
                }
            } while (Process32NextW(snapshot, &process));
        }

        CloseHandle(snapshot);
        return pids;
    }

    bool KillProcessByPid(DWORD pid, const std::unordered_set<std::wstring> &targets)
    {
        HANDLE process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (process == nullptr)
        {
            return false;
        }
        // The PID came from a snapshot and may since have been reused, so check the name on the open handle.
        std::wstring image(UNICODE_STRING_MAX_CHARS, L'\0');
        DWORD size = static_cast<DWORD>(image.size());
        const bool killed = QueryFullProcessImageNameW(process, 0, image.data(), &size) &&
                            targets.count(ToLower(std::filesystem::path(image.substr(0, size)).filename().wstring())) != 0 &&
                            TerminateProcess(process, 1);
        CloseHandle(process);
        return killed;
    }

    void WorkerLoop()
    {
        // Scan, then sleep one interval; the stop event ends the wait (and the loop) at once.
        do
        {
            std::unordered_set<std::wstring> targets;
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                if (g_state.active)
                {
                    for (const AppEntry &app : g_state.apps)
                    {
                        if (app.enabled)
                        {
                            targets.insert(ToLower(app.name));
                        }
                    }
                }
            }

            if (targets.empty())
            {
                continue;
            }

            unsigned int killed = 0;
            for (const DWORD pid : FindTargetPids(targets))
            {
                if (KillProcessByPid(pid, targets))
                {
                    ++killed;
                }
            }
            if (killed > 0)
            {
                g_killCount += killed;
                PostMessageW(g_mainWindow, WM_KILLCOUNT, 0, 0);
            }
        } while (WaitForSingleObject(g_workerStopEvent, kScanIntervalMs) == WAIT_TIMEOUT);
    }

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

    bool IsActive()
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        return g_state.active;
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

    // ---------------- UI helpers ----------------

    void UpdateStatus()
    {
        size_t total = 0;
        size_t enabled = 0;
        bool active = false;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            total = g_state.apps.size();
            active = g_state.active;
            for (const AppEntry &app : g_state.apps)
            {
                if (app.enabled)
                {
                    ++enabled;
                }
            }
        }

        wchar_t status[160];
        wsprintfW(status, L"%u of %u %s turned on  \u2022  %u closed so far",
                  static_cast<unsigned>(enabled), static_cast<unsigned>(total), total == 1 ? L"app" : L"apps",
                  static_cast<unsigned>(g_killCount.load()));
        SetWindowTextW(g_statusLabel, status);

        SetWindowTextW(g_stateLabel, active ? L"Active" : L"Paused");
        // Short enough to fit on one line at the minimum window width.
        SetWindowTextW(g_messageLabel, active ? L"Apps below are closed when they start." : L"Apps below can run until you resume.");
        SetWindowTextW(g_toggleButton, active ? L"Pause" : L"Resume");
        // The card changes colour with the state. Not g_mainWindow: this also runs in WM_CREATE, before it is set.
        RedrawWindow(GetParent(g_stateLabel), &g_statusCard, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    void RefreshListView()
    {
        g_suppressListNotifications = true;
        ListView_DeleteAllItems(g_listView);

        std::lock_guard<std::mutex> lock(g_stateMutex);
        int index = 0;
        for (const AppEntry &app : g_state.apps)
        {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = index;
            item.pszText = const_cast<wchar_t *>(app.name.c_str());
            ListView_InsertItem(g_listView, &item);
            ListView_SetCheckState(g_listView, index, app.enabled ? TRUE : FALSE);
            ++index;
        }
        g_suppressListNotifications = false;
    }

    void PersistState()
    {
        bool saved = false;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            saved = SaveSettings(g_state);
        }
        if (!saved)
        {
            MessageBoxW(g_mainWindow, L"Could not save settings. This change will be lost when the app closes.",
                        kWindowTitle, MB_OK | MB_ICONWARNING);
        }
    }

    void AddAppFromEdit(HWND hwnd)
    {
        wchar_t buffer[260]{};
        GetWindowTextW(g_editApp, buffer, ARRAYSIZE(buffer));
        // Process names have no folder, so a pasted full path is cut down to its file name.
        std::wstring name = std::filesystem::path(Trim(buffer)).filename().wstring();
        if (name.empty())
        {
            return;
        }

        if (!ToLower(name).ends_with(L".exe")) // "com.docker.backend" -> "com.docker.backend.exe"
        {
            name += L".exe";
        }

        const std::wstring lowered = ToLower(name);
        if (kProtectedProcesses.count(lowered) != 0)
        {
            MessageBoxW(hwnd, L"That process is protected and cannot be added.", kWindowTitle,
                        MB_OK | MB_ICONWARNING);
            return;
        }

        bool duplicate = false;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            duplicate = std::any_of(g_state.apps.begin(), g_state.apps.end(), [&](const AppEntry &app)
                                    { return ToLower(app.name) == lowered; });
            if (!duplicate)
            {
                g_state.apps.push_back({name, true});
            }
        }
        // Shown after the lock is released, so the worker keeps killing while the box is open.
        if (duplicate)
        {
            MessageBoxW(hwnd, L"That app is already in the list.", kWindowTitle, MB_OK | MB_ICONINFORMATION);
            return;
        }

        SetWindowTextW(g_editApp, L"");
        PersistState();
        RefreshListView();
        UpdateStatus();
    }

    void RemoveSelectedApps()
    {
        std::vector<int> selected;
        int item = -1;
        while ((item = ListView_GetNextItem(g_listView, item, LVNI_SELECTED)) != -1)
        {
            selected.push_back(item);
        }
        if (selected.empty())
        {
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            for (auto it = selected.rbegin(); it != selected.rend(); ++it)
            {
                if (*it >= 0 && static_cast<size_t>(*it) < g_state.apps.size())
                {
                    g_state.apps.erase(g_state.apps.begin() + *it);
                }
            }
        }

        PersistState();
        RefreshListView();
        UpdateStatus();
    }

    void ToggleActive()
    {
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_state.active = !g_state.active;
        }
        PersistState();
        UpdateStatus();
    }

    // Re-reads the system light/dark setting and restyles the window and every control.
    void ApplyTheme(HWND hwnd)
    {
        DWORD light = 1;
        DWORD size = sizeof(light);
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
        const BOOL dark = light == 0;
        g_theme = dark ? &kDark : &kLight;

        // Title bar: dark caption buttons, and on Windows 11 the same colour as the window body.
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &g_theme->window, sizeof(COLORREF));

        EnumChildWindows(hwnd, [](HWND child, LPARAM dark) -> BOOL
                         {
                             SetWindowTheme(child, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
                             return TRUE;
                         },
                         dark);
        SetWindowTheme(g_listView, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        if (dark)
        {
            SetWindowTheme(g_editApp, L"DarkMode_CFD", nullptr);
        }
        ListView_SetBkColor(g_listView, g_theme->card);
        ListView_SetTextBkColor(g_listView, g_theme->card);
        ListView_SetTextColor(g_listView, g_theme->text);

        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }

    // Answers WM_CTLCOLOR* with the DC brush, so there are no brush objects to create or free.
    LRESULT ControlColors(HDC dc, COLORREF text, COLORREF background)
    {
        SetTextColor(dc, text);
        SetBkColor(dc, background);
        SetDCBrushColor(dc, background);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }

    // The status card is green while active and amber while paused.
    COLORREF StatusFill()
    {
        return IsActive() ? g_theme->activeBg : g_theme->pausedBg;
    }

    // Window fill, the status card with its dot, and the list card. Themed buttons call this too (through
    // WM_ERASEBKGND, with their own DC) to fill their rounded corners, so the Pause button blends into its card.
    void PaintBackground(HWND hwnd, HDC dc)
    {
        const bool active = IsActive();
        const int saved = SaveDC(dc);
        RECT client{};
        GetClientRect(hwnd, &client);
        SelectObject(dc, GetStockObject(DC_PEN));
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, g_theme->window);
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

        const auto card = [&](const RECT &rect, COLORREF fill, COLORREF stroke)
        {
            SetDCBrushColor(dc, fill);
            SetDCPenColor(dc, stroke);
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, S(8), S(8)); // 4px corners, as in Windows 11
        };
        const COLORREF statusFill = StatusFill();
        card(g_statusCard, statusFill, statusFill);
        card(g_listCard, g_theme->card, g_theme->stroke);

        // Painted rather than a control: it is decorative, since the state label beside it says the same.
        SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(g_stateLabel, WM_GETFONT, 0, 0)));
        SetTextColor(dc, active ? g_theme->active : g_theme->paused);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, L"\u25CF", 1, &g_statusDot, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    void CreateControls(HWND hwnd)
    {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
        // Windows 11 type ramp: Body 14px, Body Strong 14px semibold, Subtitle 20px semibold.
        LOGFONTW logFont = metrics.lfMessageFont;
        wcscpy_s(logFont.lfFaceName, L"Segoe UI");
        logFont.lfHeight = -S(14);
        // The fonts live as long as the (only) window, so they are never freed.
        const HFONT uiFont = CreateFontIndirectW(&logFont);
        logFont.lfWeight = FW_SEMIBOLD;
        const HFONT strongFont = CreateFontIndirectW(&logFont);
        logFont.lfHeight = -S(20);
        const HFONT titleFont = CreateFontIndirectW(&logFont);

        // Positions are set by LayoutControls; creation order is the tab order.
        const auto make = [&](const wchar_t *cls, const wchar_t *text, DWORD style, int id, DWORD exStyle = 0)
        {
            const HWND control = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd,
                                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_instance, nullptr);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont), TRUE);
            return control;
        };

        // Status card (a WinUI InfoBar): the state, what it means, and the switch.
        g_stateLabel = make(L"STATIC", L"", SS_CENTERIMAGE, IDC_STATIC_STATE);
        SendMessageW(g_stateLabel, WM_SETFONT, reinterpret_cast<WPARAM>(titleFont), TRUE);
        g_messageLabel = make(L"STATIC", L"", SS_ENDELLIPSIS, IDC_STATIC_MESSAGE);
        g_toggleButton = make(L"BUTTON", L"", WS_TABSTOP, IDC_BTN_TOGGLE);

        // A visible label rather than only the cue banner; screen readers also take it as the box's name.
        SendMessageW(make(L"STATIC", L"Apps to close", 0, IDC_LBL_APPS), WM_SETFONT,
                     reinterpret_cast<WPARAM>(strongFont), TRUE);
        g_editApp = make(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_EDIT_APP, WS_EX_CLIENTEDGE);
        SendMessageW(g_editApp, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"Process name, e.g. notepad.exe"));
        make(L"BUTTON", L"Add", WS_TABSTOP | BS_DEFPUSHBUTTON, IDC_BTN_ADD);

        g_listView = make(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
                          IDC_LIST_APPS);
        ListView_SetExtendedListViewStyle(g_listView,
                                          LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        // A 1px-wide image list is the standard way to get taller, roomier rows.
        ListView_SetImageList(g_listView, ImageList_Create(1, S(32), ILC_COLOR, 1, 0), LVSIL_SMALL);
        LVCOLUMNW column{};
        ListView_InsertColumn(g_listView, 0, &column); // width is set by LayoutControls

        make(L"BUTTON", L"Remove selected", WS_TABSTOP, IDC_BTN_REMOVE);
        g_startupCheck = make(L"BUTTON", L"Run on startup", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_CHK_STARTUP);
        Button_SetCheck(g_startupCheck, IsStartupEnabled() ? BST_CHECKED : BST_UNCHECKED);
        // Themed checkboxes always draw their own text black, which is unreadable in dark mode. So the
        // checkbox is laid out box-only (its text stays as the accessible name) with this label beside it.
        make(L"STATIC", L"Run on startup", SS_NOTIFY | SS_CENTERIMAGE, IDC_LBL_STARTUP);

        g_statusLabel = make(L"STATIC", L"", 0, IDC_STATIC_STATUS);
        ApplyTheme(hwnd);
    }

    void LayoutControls(HWND hwnd)
    {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = client.right;
        const int height = client.bottom;
        const int margin = S(20);
        const int row = S(32);  // control height, as in Windows 11
        const int line = S(20); // one line of body text
        const int inner = width - margin * 2;

        // Status card: dot, state and Pause/Resume on the first row, what the state means under it.
        const int padX = S(16);
        const int padY = S(12);
        int y = margin;
        g_statusCard = {margin, y, width - margin, y + padY + row + line + padY};
        const int textLeft = margin + padX + S(24);
        const int buttonLeft = width - margin - padX - S(96);
        g_statusDot = {margin + padX, y + padY, textLeft, y + padY + row};
        MoveWindow(g_stateLabel, textLeft, y + padY, buttonLeft - S(8) - textLeft, row, TRUE);
        MoveWindow(g_toggleButton, buttonLeft, y + padY, S(96), row, TRUE);
        MoveWindow(g_messageLabel, textLeft, y + padY + row, width - margin - padX - textLeft, line, TRUE);

        // Apps section: label, add row, then the list card filling the space above the footer.
        y = g_statusCard.bottom + S(20);
        MoveWindow(GetDlgItem(hwnd, IDC_LBL_APPS), margin, y, inner, line, TRUE);
        y += line + S(8);
        MoveWindow(g_editApp, margin, y + S(1), inner - S(92), row - S(2), TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_BTN_ADD), width - margin - S(80), y, S(80), row, TRUE);
        y += row + S(8);

        const int statusTop = height - margin - line;
        const int footerTop = statusTop - S(8) - row;
        g_listCard = {margin, y, width - margin, footerTop - S(12)};
        const int inset = S(4); // keeps the list's square corners inside the card's rounded ones
        MoveWindow(g_listView, margin + inset, y + inset, inner - inset * 2, g_listCard.bottom - y - inset * 2, TRUE);
        ListView_SetColumnWidth(g_listView, 0, LVSCW_AUTOSIZE_USEHEADER); // fill the list's width

        MoveWindow(GetDlgItem(hwnd, IDC_BTN_REMOVE), margin, footerTop, S(130), row, TRUE);
        MoveWindow(g_startupCheck, margin + S(146), footerTop, S(15), row, TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_LBL_STARTUP), margin + S(168), footerTop, S(140), row, TRUE);
        MoveWindow(g_statusLabel, margin, statusTop, inner, line, TRUE);
    }

    void HandleListItemChanged(const NMLISTVIEW *info)
    {
        if (g_suppressListNotifications || info->iItem < 0)
        {
            return;
        }
        // Detect state-image (checkbox) changes.
        if ((info->uChanged & LVIF_STATE) == 0 ||
            ((info->uNewState ^ info->uOldState) & LVIS_STATEIMAGEMASK) == 0 ||
            (info->uOldState & LVIS_STATEIMAGEMASK) == 0)
        {
            return;
        }

        const bool checked = ListView_GetCheckState(g_listView, info->iItem) != FALSE;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            if (static_cast<size_t>(info->iItem) < g_state.apps.size())
            {
                g_state.apps[static_cast<size_t>(info->iItem)].enabled = checked;
            }
        }
        PersistState();
        UpdateStatus();
    }

    void ShowMainWindow(HWND hwnd)
    {
        ShowWindow(hwnd, SW_SHOW);
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
    }

    LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_CREATE:
            CreateControls(hwnd);
            g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
            // Explorer runs unelevated; without this an elevated copy never hears that the taskbar is back.
            ChangeWindowMessageFilterEx(hwnd, g_taskbarCreated, MSGFLT_ALLOW, nullptr);
            AddTrayIcon(hwnd);
            RefreshListView();
            UpdateStatus();
            return 0;

        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED)
            {
                ShowWindow(hwnd, SW_HIDE);
                ShowTrayBalloonOnce();
            }
            else
            {
                LayoutControls(hwnd);
            }
            return 0;

        case WM_GETMINMAXINFO:
        {
            MINMAXINFO *info = reinterpret_cast<MINMAXINFO *>(lParam);
            info->ptMinTrackSize.x = S(380);
            info->ptMinTrackSize.y = S(420);
            return 0;
        }

        case WM_CTLCOLORSTATIC:
        {
            const HWND control = reinterpret_cast<HWND>(lParam);
            if (control == g_stateLabel || control == g_messageLabel)
            {
                return ControlColors(reinterpret_cast<HDC>(wParam),
                                     control == g_stateLabel ? g_theme->text : g_theme->subtle, StatusFill());
            }
            return ControlColors(reinterpret_cast<HDC>(wParam),
                                 control == g_statusLabel ? g_theme->subtle : g_theme->text, g_theme->window);
        }

        case WM_CTLCOLOREDIT:
            return ControlColors(reinterpret_cast<HDC>(wParam), g_theme->text, g_theme->card);

        case WM_CTLCOLORBTN:
            return ControlColors(reinterpret_cast<HDC>(wParam), g_theme->text,
                                 reinterpret_cast<HWND>(lParam) == g_toggleButton ? StatusFill() : g_theme->window);

        case WM_ERASEBKGND:
            PaintBackground(hwnd, reinterpret_cast<HDC>(wParam));
            return 1;

        case WM_SETTINGCHANGE: // the user switched Windows between light and dark
            if (lParam != 0 && wcscmp(reinterpret_cast<const wchar_t *>(lParam), L"ImmersiveColorSet") == 0)
            {
                ApplyTheme(hwnd);
            }
            break;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
            case IDC_BTN_ADD:
            case IDOK: // Enter key via IsDialogMessage
                AddAppFromEdit(hwnd);
                return 0;
            case IDC_BTN_REMOVE:
                RemoveSelectedApps();
                return 0;
            case IDC_BTN_TOGGLE:
            case IDM_TRAY_TOGGLE:
                ToggleActive();
                return 0;
            case IDC_CHK_STARTUP:
                SetStartupEnabled(Button_GetCheck(g_startupCheck) == BST_CHECKED);
                return 0;
            case IDC_LBL_STARTUP:
                if (HIWORD(wParam) == STN_CLICKED)
                {
                    SendMessageW(g_startupCheck, BM_CLICK, 0, 0);
                }
                return 0;
            case IDM_TRAY_STARTUP:
                SetStartupEnabled(!IsStartupEnabled());
                Button_SetCheck(g_startupCheck, IsStartupEnabled() ? BST_CHECKED : BST_UNCHECKED);
                return 0;
            case IDM_TRAY_OPEN:
                ShowMainWindow(hwnd);
                return 0;
            case IDM_TRAY_EXIT:
                DestroyWindow(hwnd);
                return 0;
            default:
                break;
            }
            break;

        case WM_NOTIFY:
        {
            const NMHDR *header = reinterpret_cast<const NMHDR *>(lParam);
            if (header->idFrom == IDC_LIST_APPS && header->code == LVN_ITEMCHANGED)
            {
                HandleListItemChanged(reinterpret_cast<const NMLISTVIEW *>(lParam));
            }
            else if (header->idFrom == IDC_LIST_APPS && header->code == LVN_GETEMPTYMARKUP)
            {
                NMLVEMPTYMARKUP *markup = reinterpret_cast<NMLVEMPTYMARKUP *>(lParam);
                markup->dwFlags = EMF_CENTERED;
                wcscpy_s(markup->szMarkup, L"No apps yet. Add a process name above.");
                return TRUE;
            }
            else if (header->idFrom == IDC_LIST_APPS && header->code == LVN_KEYDOWN)
            {
                const NMLVKEYDOWN *key = reinterpret_cast<const NMLVKEYDOWN *>(lParam);
                if (key->wVKey == VK_DELETE)
                {
                    RemoveSelectedApps();
                }
            }
            break;
        }

        case WM_TRAYICON: // NOTIFYICON_VERSION_4: event in LOWORD(lParam), anchor point in wParam
            switch (LOWORD(lParam))
            {
            case WM_LBUTTONDBLCLK:
            case NIN_KEYSELECT: // Enter or Space on the focused icon
                SendMessageW(hwnd, WM_COMMAND, IDM_TRAY_OPEN, 0);
                break;
            case WM_CONTEXTMENU: // right-click, or the menu key / Shift+F10
                ShowTrayMenu(hwnd, GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam));
                break;
            default:
                break;
            }
            return 0;

        case WM_KILLCOUNT:
            UpdateStatus();
            return 0;

        case WM_CLOSE: // close button hides to tray; exit via tray menu
            ShowWindow(hwnd, SW_HIDE);
            ShowTrayBalloonOnce();
            return 0;

        case WM_DESTROY:
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;

        default:
            if (g_taskbarCreated != 0 && message == g_taskbarCreated)
            {
                AddTrayIcon(hwnd);
                return 0;
            }
            break;
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR commandLine, int)
{
    g_instance = hInstance;
    g_dpi = static_cast<int>(GetDpiForSystem());

    // Single instance: a second launch just surfaces the first. The mutex is held until exit.
    CreateMutexW(nullptr, TRUE, kMutexName);
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (const HWND existing = FindWindowW(kWindowClass, nullptr))
        {
            ShowMainWindow(existing);
        }
        return 0;
    }

    const bool startMinimized = commandLine != nullptr && wcsstr(commandLine, L"--minimized") != nullptr;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    LoadSettings(g_state);

    // Opt the process into dark menus and scrollbars. uxtheme ordinal 135 (SetPreferredAppMode,
    // 1 = AllowDark) is undocumented but unchanged since Windows 10 1903; without it the app still works.
    if (const HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    {
        if (const FARPROC setPreferredAppMode = GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)))
        {
            reinterpret_cast<int(WINAPI *)(int)>(setPreferredAppMode)(1);
        }
    }

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WndProc;
    windowClass.hInstance = hInstance;
    windowClass.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    windowClass.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    windowClass.style = CS_HREDRAW | CS_VREDRAW; // the cards are drawn to the window's size
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClass;
    RegisterClassExW(&windowClass);

    g_mainWindow = CreateWindowExW(0, kWindowClass, kWindowTitle,
                                   WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, // children are not painted over, so no flicker
                                   CW_USEDEFAULT, CW_USEDEFAULT, S(440), S(540),
                                   nullptr, nullptr, hInstance, nullptr);
    if (g_mainWindow == nullptr)
    {
        return 1;
    }

    if (!startMinimized)
    {
        ShowWindow(g_mainWindow, SW_SHOW);
        UpdateWindow(g_mainWindow);
    }

    g_workerStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread worker(WorkerLoop);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        if (IsDialogMessageW(g_mainWindow, &msg))
        {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Settings are saved on every change, and the OS reclaims handles and GDI objects on exit.
    SetEvent(g_workerStopEvent);
    worker.join();
    return static_cast<int>(msg.wParam);
}
