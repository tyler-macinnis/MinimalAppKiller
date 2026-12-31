// The tray icon, its one-time balloon and its right-click menu.
#pragma once

#include "app.h"

void AddTrayIcon(HWND hwnd);
void RemoveTrayIcon();
void ShowTrayBalloonOnce();
void ShowTrayMenu(HWND hwnd, int x, int y);
