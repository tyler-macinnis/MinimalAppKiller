// What every module shares: the instance, the main window, and the names and message IDs they agree on.
#pragma once

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

constexpr wchar_t kWindowTitle[] = L"Minimal App Killer";
constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_KILLCOUNT = WM_APP + 2; // posted by the worker after it kills something

extern HINSTANCE g_instance;
extern HWND g_mainWindow;
