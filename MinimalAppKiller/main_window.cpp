#include "main_window.h"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <cwchar>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "app_state.h"
#include "resource.h"
#include "settings.h"
#include "tray.h"
#include "worker.h"

// shortcut: sized for the primary monitor's DPI only, handle WM_DPICHANGED if mixed-DPI setups matter
int g_dpi = 96;

// Scales a 96-DPI pixel measurement to the display.
int S(int px)
{
    return MulDiv(px, g_dpi, 96);
}

namespace
{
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
    UINT g_taskbarCreated = 0; // registered message Explorer broadcasts when the taskbar is (re)created
    bool g_suppressListNotifications = false;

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
        switch (AddApp(buffer))
        {
        case AddResult::Protected:
            MessageBoxW(hwnd, L"That process is protected and cannot be added.", kWindowTitle,
                        MB_OK | MB_ICONWARNING);
            break;
        case AddResult::Duplicate:
            MessageBoxW(hwnd, L"That app is already in the list.", kWindowTitle, MB_OK | MB_ICONINFORMATION);
            break;
        case AddResult::Added:
            SetWindowTextW(g_editApp, L"");
            PersistState();
            RefreshListView();
            UpdateStatus();
            break;
        default: // nothing typed
            break;
        }
    }

    // Offers the apps running now, so nobody has to look a process name up in Task Manager.
    void ShowRunningAppsMenu(HWND hwnd)
    {
        // A process counts as an app when it owns a visible, titled window that is not a tool window or cloaked.
        // shortcut: a Store app's window belongs to ApplicationFrameHost.exe, so the app itself lands under
        // "Background processes"; map those windows to their process if that turns out to confuse people
        std::unordered_set<DWORD> windowed;
        EnumWindows([](HWND window, LPARAM pids) -> BOOL
                    {
                        wchar_t title[2]{};
                        BOOL cloaked = FALSE;
                        DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                        if (IsWindowVisible(window) && !cloaked && GetWindowTextW(window, title, ARRAYSIZE(title)) > 0 &&
                            (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0)
                        {
                            DWORD pid = 0;
                            GetWindowThreadProcessId(window, &pid);
                            reinterpret_cast<std::unordered_set<DWORD> *>(pids)->insert(pid);
                        }
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&windowed));

        std::unordered_set<std::wstring> listed;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            for (const AppEntry &app : g_state.apps)
            {
                listed.insert(ToLower(app.name));
            }
        }

        DWORD ownSession = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &ownSession);
        std::map<std::wstring, std::pair<std::wstring, bool>> found; // lower-case name -> name, has a window
        ForEachProcess([&](const PROCESSENTRY32W &process)
                       {
                           const std::wstring lowered = ToLower(process.szExeFile);
                           DWORD session = 0;
                           // Other sessions hold services and other users' apps, which are not this user's to pick.
                           // AddApp would append ".exe" to any other kind of name, which then matches nothing.
                           if (process.th32ProcessID != GetCurrentProcessId() && lowered.ends_with(L".exe") &&
                               kProtectedProcesses.count(lowered) == 0 && listed.count(lowered) == 0 &&
                               ProcessIdToSessionId(process.th32ProcessID, &session) && session == ownSession)
                           {
                               bool &hasWindow = found.try_emplace(lowered, process.szExeFile, false).first->second.second;
                               hasWindow = hasWindow || windowed.count(process.th32ProcessID) != 0;
                           }
                       });

        const HMENU menu = CreatePopupMenu();
        const HMENU background = CreatePopupMenu();
        std::vector<std::wstring> names; // a menu item's ID is its index here, plus one
        for (const auto &[lowered, app] : found)
        {
            names.push_back(app.first);
            AppendMenuW(app.second ? menu : background, MF_STRING, names.size(), app.first.c_str());
        }
        if (GetMenuItemCount(background) > 0)
        {
            if (GetMenuItemCount(menu) > 0)
            {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(background), L"Background processes");
        }
        else
        {
            DestroyMenu(background); // never attached, so destroying the main menu would not free it
            if (names.empty())
            {
                AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No other apps are running");
            }
        }

        RECT edit{};
        GetWindowRect(g_editApp, &edit); // opens under the box it fills, like a combo box
        const int choice = TrackPopupMenu(menu, TPM_RETURNCMD, edit.left, edit.bottom, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (choice > 0)
        {
            // Not added yet: adding closes the app within a second, so a mis-click must still need Enter or Add.
            SetWindowTextW(g_editApp, names[static_cast<size_t>(choice) - 1].c_str());
            SetFocus(g_editApp);
            Edit_SetSel(g_editApp, 0, -1);
            // SetFocus skips the dialog manager, which would otherwise hand the default-button look back to Add.
            SendDlgItemMessageW(hwnd, IDC_BTN_PICK, BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
            SendDlgItemMessageW(hwnd, IDC_BTN_ADD, BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);
        }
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
        // The text is the accessible name; WM_NOTIFY draws a drop-down arrow in its place.
        make(L"BUTTON", L"Running apps", WS_TABSTOP, IDC_BTN_PICK);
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
        const int addLeft = width - margin - S(72); // narrow enough that the cue text fits at the minimum width
        const int pickLeft = addLeft - S(8) - row;  // square, and close to the box it fills
        MoveWindow(g_editApp, margin, y + S(1), pickLeft - S(4) - margin, row - S(2), TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_BTN_PICK), pickLeft, y, row, row, TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_BTN_ADD), addLeft, y, S(72), row, TRUE);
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
} // namespace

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
        case IDC_BTN_PICK:
            ShowRunningAppsMenu(hwnd);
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
        else if (header->idFrom == IDC_BTN_PICK && header->code == NM_CUSTOMDRAW)
        {
            // By this stage the themed frame is drawn; the arrow replaces only the text, so the focus
            // rectangle that the skipped default drawing would have added is drawn here too.
            const NMCUSTOMDRAW *draw = reinterpret_cast<const NMCUSTOMDRAW *>(lParam);
            if (draw->dwDrawStage == CDDS_PREPAINT)
            {
                RECT rect = draw->rc;
                SetBkMode(draw->hdc, TRANSPARENT);
                SetTextColor(draw->hdc, g_theme->text);
                DrawTextW(draw->hdc, L"\u25BE", 1, &rect, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
                if ((draw->uItemState & CDIS_FOCUS) != 0 &&
                    (SendMessageW(header->hwndFrom, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) == 0)
                {
                    InflateRect(&rect, -S(3), -S(3));
                    DrawFocusRect(draw->hdc, &rect);
                }
                return CDRF_SKIPDEFAULT;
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
