# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.4.0] - 2026-12-31

### Added

- Pick an app from what is running. The arrow beside the Add box lists the apps running now, so you no longer have to look up a process name. Picking one fills the box, and Enter or Add confirms it.

### Changed

- `sihost.exe`, `ctfmon.exe` and `fontdrvhost.exe` are now protected and cannot be added. Existing entries for them are dropped.

### Fixed

- A path pasted with quotes around it (Windows 11 "Copy as path") was saved as a name that never matched. It is now cut down to the file name like any other path.

## [1.3.0] - 2026-12-11

### Changed

- A cleaner Windows 11 look. The top of the window is now a green (active) or amber (paused) banner that says what the state means, with Pause/Resume inside it.
- The app list has an "Apps to close" heading and sits in its own card, and the counts read "1 app" or "3 apps" instead of "app(s)".

## [1.2.0] - 2026-12-04

### Added

- The tray icon works from the keyboard: Enter or Space opens the window, the menu key opens the menu.

### Changed

- `explorer.exe` and `taskmgr.exe` are now protected and cannot be added. Existing entries for them are dropped.
- Pasting a full path keeps only the file name, and `.exe` is added unless the name already ends in it.

### Fixed

- The tray icon now comes back after Windows Explorer restarts, instead of leaving the app running with no way to quit.
- Apps kept running while the "already in the list" message was open.
- Protected processes could still be killed if they were written into `settings.ini` by hand.
- Settings could be lost if the app or PC stopped mid-save, and failed saves went unnoticed. They are now saved safely and a failure shows a warning.
- A process that took over a just-closed target's ID could be killed by mistake.
- Uninstalling left a broken startup entry if "Run on startup" was turned on in the app.

## [1.1.0] - 2026-11-17

### Added

- Dark mode: the app follows the Windows light/dark setting and switches live.
- Windows 11 styling, with a title bar that matches the window.
- High-DPI scaling, so the window is correctly sized on scaled displays.
- A hint in the app list when it is empty.

### Changed

- Roomier layout with taller list rows.
- Trimmed README and added a VS Code build task.

### Fixed

- Settings failing to save for Windows usernames with non-ASCII characters.

## [1.0.0] - 2026-06-12

### Added

- Complete rewrite as a lightweight native Windows GUI application (no console window).
- Clean, simple interface for managing the list of apps to kill.
- Per-app enable/disable checkboxes — toggle apps without removing them.
- Settings persisted to `%APPDATA%\MinimalAppKiller\settings.ini`.
- System tray support: closing or minimizing keeps the app running in the background.
- Tray context menu with Open, Active toggle, Run on startup, and Exit.
- "Run on startup" option (starts minimized to the tray).
- Pause/Resume button to temporarily stop killing apps.
- Kill counter and live status display.
- Safety blocklist preventing critical Windows system processes from being added.
- Inno Setup installer with optional desktop icon and startup tasks.
- GitHub Actions CI workflow (build + installer artifacts).
- GitHub Actions Release workflow publishing the installer and portable executable.

### Removed

- Terminal/console interface and `appkiller.conf` configuration file.
