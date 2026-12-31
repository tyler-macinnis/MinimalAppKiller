#include "settings.h"

#include "app.h"
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_set>

namespace
{
    constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr wchar_t kRunValueName[] = L"MinimalAppKiller";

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
} // namespace

// ---------------- Settings persistence ----------------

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
