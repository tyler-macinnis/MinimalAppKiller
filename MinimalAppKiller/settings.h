// Everything that persists: the settings file and the Run-on-startup registry value.
#pragma once

#include "app_state.h"

void LoadSettings(AppState &state);
bool SaveSettings(const AppState &state);

bool IsStartupEnabled();
void SetStartupEnabled(bool enable);
