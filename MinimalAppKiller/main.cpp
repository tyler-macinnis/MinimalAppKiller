// MinimalAppKiller - lightweight tray-based GUI app that automatically
// terminates user-selected processes.

#include "app.h"
#include <commctrl.h>

#include <cwchar>
#include <thread>

#include "app_state.h"
#include "main_window.h"
#include "resource.h"
#include "settings.h"
#include "worker.h"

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
    constexpr wchar_t kMutexName[] = L"Local\\MinimalAppKillerSingleInstance";
} // namespace

HINSTANCE g_instance = nullptr;
HWND g_mainWindow = nullptr;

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
