#include "app_state.h"

#include <algorithm>
#include <cwctype>
#include <filesystem>

AppState g_state;
std::mutex g_stateMutex;

// Processes that must never be kill targets (checked when adding and when loading settings).
// explorer.exe and taskmgr.exe are here because killing both at every sign-in locks the user out.
// sihost.exe, ctfmon.exe and fontdrvhost.exe are here because the picker would offer them and the session needs them.
const std::unordered_set<std::wstring> kProtectedProcesses = {
    L"minimalappkiller.exe", L"csrss.exe", L"wininit.exe", L"winlogon.exe",
    L"services.exe", L"lsass.exe", L"smss.exe", L"svchost.exe",
    L"dwm.exe", L"explorer.exe", L"taskmgr.exe", L"sihost.exe",
    L"ctfmon.exe", L"fontdrvhost.exe"};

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

bool IsActive()
{
    std::lock_guard<std::mutex> lock(g_stateMutex);
    return g_state.active;
}

// The only way a name gets into the list at run time, so no entry path (typing, or the picker through the
// edit box) can skip the protected check. It shows no UI: the caller does that, after the lock here is released.
AddResult AddApp(std::wstring input)
{
    std::erase(input, L'"'); // "Copy as path" wraps the path in quotes, and no file name can contain one
    // Process names have no folder, so a full path is cut down to its file name.
    std::wstring name = std::filesystem::path(Trim(input)).filename().wstring();
    if (name.empty())
    {
        return AddResult::Empty;
    }

    if (!ToLower(name).ends_with(L".exe")) // "com.docker.backend" -> "com.docker.backend.exe"
    {
        name += L".exe";
    }

    const std::wstring lowered = ToLower(name);
    if (kProtectedProcesses.count(lowered) != 0)
    {
        return AddResult::Protected;
    }

    std::lock_guard<std::mutex> lock(g_stateMutex);
    if (std::any_of(g_state.apps.begin(), g_state.apps.end(), [&](const AppEntry &app)
                    { return ToLower(app.name) == lowered; }))
    {
        return AddResult::Duplicate;
    }
    g_state.apps.push_back({name, true});
    return AddResult::Added;
}
