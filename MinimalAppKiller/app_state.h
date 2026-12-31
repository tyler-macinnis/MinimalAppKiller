// The app list and its rules: what is in it, what may never be in it, and the text helpers that compare names.
#pragma once

#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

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

// Shared by the UI thread and the worker; lock g_stateMutex around every use of g_state.
extern AppState g_state;
extern std::mutex g_stateMutex;

extern const std::unordered_set<std::wstring> kProtectedProcesses;

std::wstring Trim(const std::wstring &value);
std::wstring ToLower(std::wstring value);

bool IsActive();

enum class AddResult
{
    Added,
    Empty,
    Protected,
    Duplicate
};

AddResult AddApp(std::wstring input);
