# WinTrack C++ backend (port in progress)

Behavior-compatible port of the Rust `src-tauri` backend (v2.4.0). The React frontend and
the SQLite file format stay unchanged.

## Status
| Phase | Scope | State |
|---|---|---|
| 0 | Command contract | done |
| 1 | `database` + `export` (portable core) | done: 129 checks pass, clean under ASan/UBSan (Linux) |
| 2 | monitoring, icons, UWP, PWA | written. Portable logic tested (135 checks, ASan/UBSan/TSan clean). Win32 code cross-compiles and links with MinGW but has NOT been run: test with `win_probe` |
| 3 | WebView2 host + IPC bridge + `bridge.ts` shim | written. Frontend patch builds (tsc + vite); router/IPC tested (97 checks). Windows host compiles against real Win32 headers; `host_window.cpp` was only checked against my own WebView2 stub, never against the real SDK, and nothing has run on Windows |
| 4 | tray, hide-to-tray, start-minimised, notifications | written and wired in `main.cpp` (tray + notifications + start-minimised: compile/link-checked only, never run) |
| 5 | limits/reminders/soft-lock window | limits/reminders/extension logic tested (Linux); soft-lock window written and wired, never run on Windows |
| 6 | installer + full QA | not started |

## Build (portable core + tests)
    cmake -S . -B build
    cmake --build build
    ./build/db_harness        # Windows: build\Debug\db_harness.exe

Dependencies: SQLite3, nlohmann_json, CMake >= 3.20, a C++20 compiler.
With vcpkg on Windows: `vcpkg install sqlite3 nlohmann-json`, then pass
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`.

## Design notes
* `Database` owns one connection and is not internally locked. The caller holds the
  AppState mutex, exactly as the Rust build did.
* Windows-only services used by `upsertApp` (friendly name, icon extraction, PWA check) come
  in through `PlatformHooks`; the portable build uses no-op defaults.
* Parity details kept on purpose: `update_app_reminder_interval` is unvalidated, Reset Data
  also deletes `apps`, and malformed `update_settings` values fall back to the same defaults
  as Rust (polling 500, idle 1, start_minimized false).
* Known, deliberate differences: ASCII-only lower-casing/trimming (Rust used Unicode);
  CSV quoting follows the "quote when needed" rule of the Rust `csv` crate.

## Phase 2 layout
* Portable (tested on Linux): `browser_pwa`, `manifest_icons`, `friendly_name`, `tracker`
  (session / limit / reminder / soft-lock decisions), `monitor_loop`, `app_state.h`.
* Windows-only (`src/win/`): `win_icons` (GDI -> BGRA -> WIC PNG -> Base64), `foreground`
  (foreground window, AUMID, monitor bounds, idle time), `win_hooks` (wires them into `Database`).
* `tools/win_probe.cpp`: manual checks. Build target `win_probe` on Windows:
      win_probe fg 20                      switch between Win32 / UWP / PWA windows
      win_probe icon "C:\\Windows\\notepad.exe" notepad.png
      win_probe icon "Microsoft.WindowsCalculator_8wekyb3d8bbwe!App" calc.png
      win_probe name "C:\\Windows\\notepad.exe"
      win_probe idle

## Rule for the shell (Phase 3/4)
`IMonitorHost` callbacks are invoked while the AppState mutex is held. They must never block
on the UI thread (use PostMessage/queued dispatch), or a UI command waiting for the mutex
will deadlock with the monitor thread.

## Phase 3: running the app on Windows

### 1. Patch the frontend (targeted diffs, 5 files + 1 new file)
From your React project root (the folder with package.json):

    patch -p1 < frontend/phase3-frontend.patch        (or: git apply frontend/phase3-frontend.patch)
    npm install            # drops the 5 @tauri-apps packages
    npm run build          # produces dist/

If the patch reports CRLF problems use `git apply --ignore-whitespace`.
The patch only touches: `src/utils/bridge.ts` (new), `src/utils/api.ts`, `src/App.tsx`,
`src/pages/SoftLockPage.tsx`, `package.json`, `vite.config.ts`. Verified here: it applies cleanly to the
v2.4.0 sources, `tsc` passes and `vite build` succeeds (bundle 564 kB, no Tauri references).

### 2. Build WinTrack.exe
Needs the WebView2 SDK (NuGet package `Microsoft.Web.WebView2`, extracted) or vcpkg `webview2`:

    cmake -S . -B build -DWEBVIEW2_SDK_DIR=C:/path/to/Microsoft.Web.WebView2.x.y.z -DWINTRACK_DIST_DIR=C:/path/to/project/dist
    cmake --build build --config Release

The executable must be named `WinTrack.exe` (the tracker skips its own process by that name).
Runtime: the Evergreen WebView2 Runtime (already present on Windows 11 and current Windows 10).

### 3. Safe first run (uses a COPY of your data, not the real database)
    WinTrack.exe --db C:\temp\wintrack-copy.db --dist <dist folder>
    WinTrack.exe --dev --db C:\temp\wintrack-copy.db      # with `npm run dev` running

## Phases 4 and 5: tray, notifications, soft lock (now wired in main.cpp)
* **Tray** (`win/shell_window`): left-click opens; menu = Open WinTrack / Pause Tracking / Resume Tracking / Exit.
  The icon is re-added if Explorer restarts and retried at login if the shell is not ready yet.
* **Close button hides to the tray**; only tray "Exit" quits. **Start minimised** follows the
  `start_minimized` setting (default on), read before the window exists, so there is no flash.
  `--hidden` (passed by autostart) is accepted but not used, exactly like the original app.
* **Notifications**: tray balloon API, which Windows 10/11 shows as a toast (no app-registration needed).
  Limit/reminder notifications now honour the Settings toggle (the original ignored it).
* **Soft lock**: borderless, always-on-top window covering the monitor the app was on
  (`SoftLockCoordinator`, `win/host_window`). Closing it clears all "active" flags, as in the original.
  Extension (5 min), countdown and "close app" live in the unchanged React page + commands.
* Startup failures (missing WebView2 runtime) now use a force-close path so a hide-to-tray window cannot
  be left running invisibly.

### Fixes made on top of the original behaviour (all tested; Windows parts compile-checked only)
1. **Soft lock "Close App" no longer kills by image name.** The old `taskkill /F /T /IM <name>` closed every
   process with that name (a whole browser for one PWA; every Store app via ApplicationFrameHost).
   Now only the window the limit was hit in is closed (`SoftLockCoordinator::closeTarget`,
   `win/shell_services::closeWindowTargeted`): WM_CLOSE to that window after checking it still belongs to the
   recorded process. Browsers, PWAs and UWP hosts are only ever asked to close that window; any other app
   that is still running after 3 s is terminated by process id (that process only). If the soft lock is
   gone or the name does not match, nothing is closed.
2. **The open session is saved on exit, sleep and shutdown/logoff** (`Tracker::flushSession()`, thread-safe,
   called from tray Exit, WM_POWERBROADCAST/PBT_APMSUSPEND and WM_ENDSESSION).
3. **Reminder interval is validated**: 0 = off, otherwise 1..1440 minutes; negative or larger values are
   rejected with a clear error (the UI only offers Off, 1, 5, 10, 15, 20, 25, 30).
4. **Notifications honour Settings -> Notifications.** When off, nothing is shown and nothing is marked as
   sent, so enabling it later the same day still delivers it. Soft lock is not affected by this toggle.

### Still open (not changed)
* Friendly-name matching is loose (a short exe name such as `a.exe` matches any shortcut containing "a").
* Friendly-name and icon lookups run on every 1 s tick (Start Menu scan, PWA shortcut parsing): a cache would
  cut CPU use.

### First run checklist (Windows)
Apply the frontend patch + build the UI, build WinTrack.exe, run with `--db <copy of your database>`:
tray icon appears; close button hides the window; tray Open restores it; Pause/Resume change tracking;
set a 15-minute limit with soft lock on a test app and confirm notification, then soft-lock window on
the right monitor; export a CSV/JSON through the save dialog; Settings -> autostart toggle.
