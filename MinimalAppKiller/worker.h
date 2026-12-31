// The background thread that finds and closes the enabled apps, and the process walk it shares with the picker.
#pragma once

#include "app.h"
#include <tlhelp32.h>

#include <atomic>
#include <functional>

extern std::atomic<unsigned long long> g_killCount;
extern HANDLE g_workerStopEvent;

// Calls visit for every process in a Toolhelp snapshot, or not at all if the snapshot cannot be taken.
void ForEachProcess(const std::function<void(const PROCESSENTRY32W &)> &visit);

void WorkerLoop();
