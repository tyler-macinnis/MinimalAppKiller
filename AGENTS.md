# AGENTS.md

Minimal App Killer is a native Win32 tray app in C++20. It has no dependencies beyond Windows system libraries, which `main.cpp` links with `#pragma comment(lib, ...)`. There is no test suite, so a clean Release x64 build is the check.

## Build

MSBuild is usually not on PATH. `.vscode/tasks.json` holds the build command, which finds MSBuild through `vswhere`. The output is `x64\Release\MinimalAppKiller.exe`.

The project builds at warning level 4, so keep new code warning-free. CI (`.github/workflows/ci.yml`) pins `/p:PlatformToolset=v143` and also builds the Inno Setup installer.

## Architecture (`MinimalAppKiller/`)

- **Two threads.** The UI thread runs the window (`main_window.cpp`) and tray (`tray.cpp`). `WorkerLoop` (`worker.cpp`) runs on a `std::thread` and closes the enabled apps every `kScanIntervalMs`. `g_state` (the app list plus the paused flag, `app_state.h`) is shared and guarded by `g_stateMutex`. The worker copies the target set under the lock and works outside it. It reports kills only by bumping the atomic `g_killCount` and posting `WM_KILLCOUNT` to the window. It never touches UI.
- **Kill safety.** `KillProcessByPid` (`worker.cpp`) re-checks the image name on the opened handle, because the PID came from the snapshot and may have been reused. `kProtectedProcesses` (`app_state.cpp`) is enforced in two places: when a name is added (`AddApp`), and again in `LoadSettings`, because `settings.ini` can be edited by hand. Any new way of getting names into the list must check it too.
- **Persistence.** Settings live in `%APPDATA%\MinimalAppKiller\settings.ini`, a custom line format (`active=`, `app=name|0/1`) in UTF-8, not real INI. `SaveSettings` (`settings.cpp`) writes a `.tmp` file and swaps it in with `MoveFileExW`. Save through `PersistState` (`main_window.cpp`), which warns the user if the save fails. Keep both behaviours.
- **Startup.** The app's "Run on startup" box (through `SetStartupEnabled` in `settings.cpp`) and the installer's startup task write the same HKCU `Run` value (`MinimalAppKiller`, launched with `--minimized`). The installer removes it on uninstall either way. If you change the value name or arguments, change both places.
- **UI.** Sizes go through `S()` for DPI scaling, and colours come from the `kLight`/`kDark` palettes through `g_theme`, so every control works in light and dark.

## Releasing

1. Bump `APP_VERSION_*` and `APP_VERSION_STRING` in `MinimalAppKiller/version.h`.
2. Give `CHANGELOG.md` a `## [x.y.z] - date` entry (Keep a Changelog format), renaming `## [Unreleased]` if it is there.
3. Push a `vx.y.z` tag.

`release.yml` fails if the tag does not match `APP_VERSION_STRING` or if the CHANGELOG has no entry for that version. It publishes that entry as the release notes.

The installer's file name is set in three places: `OutputBaseFilename` in `installer/MinimalAppKiller.iss`, the `gh release create` line in `release.yml` (it uploads the installer and `MinimalAppKiller.exe` by path; the text after `#` is only a display label), and the README. Keep all three in sync.

## Conventions

Comments explain *why*, in one line. A known limitation is marked `// shortcut: <the limit>, <when to upgrade>`. CHANGELOG entries describe what the user sees, in plain language.
