// The main window: theme and painting, controls, layout, the running-apps picker and the window procedure.
#pragma once

#include "app.h"

extern int g_dpi;

int S(int px);
void ShowMainWindow(HWND hwnd);
LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
