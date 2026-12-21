# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Minimal App Killer is a single-file native Win32 tray app in C++20. It has no dependencies beyond Windows system libraries, which `main.cpp` links with `#pragma comment(lib, ...)`. There is no test suite, so a clean Release x64 build is the check.

## Build

MSBuild is usually not on PATH. The VS Code default build task (`Ctrl+Shift+B`, `.vscode/tasks.json`) finds it through `vswhere`. From a Developer prompt:

```powershell
msbuild MinimalAppKiller.sln /p:Configuration=Release /p:Platform=x64
```

The output is `x64\Release\MinimalAppKiller.exe`. CI (`.github/workflows/ci.yml`) also pins `/p:PlatformToolset=v143` and builds the Inno Setup installer:

```powershell
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" installer\MinimalAppKiller.iss /DAppVersion=0.0.0
```

The installer goes to `dist\`. The project builds at warning level 4, so keep new code warning-free.

## Architecture (`MinimalAppKiller/main.cpp`)

- **Two threads.** The UI thread runs the window and tray. `WorkerLoop` runs on a `std::thread`: it scans with a Toolhelp snapshot and terminates enabled targets every `kScanIntervalMs`, and it waits on `g_workerStopEvent` so shutdown is immediate. `g_state` (the app list plus the paused flag) is shared and guarded by `g_stateMutex`. The worker copies the target set under the lock and works outside it. It reports kills only by bumping the atomic `g_killCount` and posting `WM_KILLCOUNT` to the window. It never touches UI.
- **Kill safety.** `KillProcessByPid` re-checks the image name on the opened handle, because the PID came from the snapshot and may have been reused. `kProtectedProcesses` is enforced in two places: when a name is added, and again in `LoadSettings`, because `settings.ini` can be edited by hand. Any new way of getting names into the list must check it too.
- **Persistence.** Settings live in `%APPDATA%\MinimalAppKiller\settings.ini`, a custom line format (`active=`, `app=name|0/1`) in UTF-8, not real INI. `SaveSettings` writes a `.tmp` file and swaps it in with `MoveFileExW`. Save through `PersistState`, which warns the user if the save fails. Keep both behaviours.
- **Startup.** The app's "Run on startup" box and the installer's startup task write the same HKCU `Run` value (`MinimalAppKiller`, launched with `--minimized`). The installer removes it on uninstall either way. If you change the value name or arguments, change both places.
- **Single instance.** A named mutex makes a second launch bring up the first instance's window (found by `kWindowClass`) and exit.
- **Tray.** The tray icon is re-added when the `TaskbarCreated` message arrives, because an Explorer restart drops it.
- **Theme.** The app follows the system light/dark setting through `WM_SETTINGCHANGE`, using the `kLight`/`kDark` palettes, DWM title-bar attributes, and undocumented uxtheme ordinal 135. Sizes go through `S()` for DPI scaling. It uses the system DPI only, and a `shortcut:` comment marks that limit.

Control and menu IDs are in `resource.h`. The version is in `version.h`, which the `.rc` file also reads.

## Releasing

1. Bump `APP_VERSION_*` and `APP_VERSION_STRING` in `MinimalAppKiller/version.h`.
2. Add a `## [x.y.z] - date` entry to `CHANGELOG.md` (Keep a Changelog format).
3. Push a `vx.y.z` tag.

`release.yml` fails if the tag does not match `APP_VERSION_STRING` or if the CHANGELOG has no entry for that version. It publishes that entry as the release notes. The installer's file name comes from `OutputBaseFilename` in `installer/MinimalAppKiller.iss`. `release.yml`'s `gh release create` line uploads it and `MinimalAppKiller.exe` by path (the text after `#` is only a display label), and the README lists both file names. Keep all three in sync.

## Conventions

Comments explain *why*, in one line. A known limitation is marked `// shortcut: <the limit>, <when to upgrade>`. CHANGELOG entries describe what the user sees, in plain language.
