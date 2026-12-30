# BLaunch and Flux Launcher

BLaunch 0.1.0 (Dec 30, 2026 checkout, Blood `0.0.27`) and Flux Launcher v0.1.148, Windows x64. Flux measurements taken 28 December 2026; BLaunch size, memory, idle CPU, and test counts updated 30 December 2026 (see [perf-profile.md](perf-profile.md)).

**BLaunch is 3.78 MB and Flux portable is 3.34 MB.** Both are single application executables. Flux's installer download is 3.88 MB. Both use shared Windows and Microsoft VC++ runtime libraries.

## Size and memory

| Parameter | BLaunch | Flux Launcher |
| --- | --- | --- |
| Download | 3.78 MB portable executable | 3.34 MB portable executable or 3.88 MB installer |
| Portable application | 3.78 MB, 1 file | 3.34 MB, 1 file |
| .NET runtime | None required | None required |
| Other runtime dependencies | Imports Microsoft VC++ runtime and Windows libraries | Requires Microsoft VC++ 2015–2022 x64 and Windows libraries |
| Hidden working set | 123 MB (110 MB after idle) | 39 MB |
| Hidden private memory | 112 MB | 15 MB |
| Visible working / private | 138 / 120 MB, palette open | 58 / 28 MB, window forced visible |
| Settings working / private | 127 / 117 MB (112 MB priv after close) | Not measured |
| Idle CPU (10 s, hidden tray) | 31.3 ms (~0.31% of 1 core; 153–222 ctx sw.) | Not measured |
| Threads, hidden | 14 | 23 |
| Handles, hidden | 565 | 404 |

The portable sizes exclude shared runtime libraries. Flux's visible window was forced open for measurement, so its query state is unknown. BLaunch now defaults to grayscale text (`BLOOD_UI_CLEARTYPE=0`) and adaptive `250 ms` hidden idle polling (`WM_NULL` instant wake), lowering hidden private memory from 166 MB to 112 MB and Settings open from 258 MB to 117 MB; the remaining baseline reflects the Blood `pkg/ui` D3D12/DirectWrite host. Allocation stacks and GPU usage remain unmeasured.

## How to read the numbers

All sizes use decimal MB. Installed size counts the application folder and bundled components. Shared Windows components, user settings, caches and separately installed plugins are excluded. Download size and installed size are separate measures.

Memory is from local Windows process counters. Working set is resident memory, including shared pages. Private memory is committed memory owned by the process. Samples cover the main process only and do not measure GPU memory. Results vary with uptime, window state and configuration.

## Feature comparison

| Parameter | BLaunch | Flux Launcher |
| --- | --- | --- |
| Open launcher | Shift+Esc by default | Alt+Space by default |
| App search | Start Menu and Store apps, fuzzy ranking | App-first search with deduplication |
| File search | Explicit paths/URLs, plus scoped `file <name>` Windows Search | Everything IPC for indexed files and folders |
| Keyboard navigation | Arrows, paging, Tab, Ctrl+K/Ctrl+O actions, F1 preview | Arrows, Tab, action mode, history and copy path |
| History and ranking | Recent queries, usage boost, and Pin/Hide item overrides | Selectable history, pins and app/file ranking |
| Window position | Drag handle, upper/center/remember placement | Cursor monitor and configurable placement |
| Appearance | Themes, adjustable width and result badges | Windows Acrylic and accent color |
| Settings | Integrated library, shortcuts and plugins | General, appearance, plugins and ranking |
| Text expansion | Global triggers, per-app exclusions and templates | No equivalent documented |
| Game mode | Manual hotkey pause | Manual Game Mode and fullscreen-aware suppression |
| Plugins | Built-in utilities and out-of-process JSON-RPC plugins | Flow executable plugins and an isolated native plugin host |
| Automation | CLI and IPC commands | No equivalent CLI/IPC workflow verified |
| Distribution | Portable executable | Portable, installer and WinGet |

## Two provider examples

| Parameter | BLaunch | Flux Launcher |
| --- | --- | --- |
| Calculator | `= (12 + 8) * 3.5` shows a result card | `(12 + 8) * 3.5` evaluates and copies the result |
| Web search | `w g space exploration` selects Google | `g space exploration` selects Google |

These examples describe the implementations. Browser launch and clipboard behavior were not verified interactively.

## What was tested

| Check | BLaunch | Flux Launcher |
| --- | --- | --- |
| Automated tests | 147 tests passed | 77 core and SDK tests passed, 1 ignored. 95 selected launcher tests passed. |
| Build and static checks | Blood check, lint and verified build passed | Pinned Rust source tested; portable release hash verified |
| Live UI and keyboard | Window placement checked at 96 DPI. Desktop smoke stopped before keyboard checks because it expects the old window class. | Hidden and forced-visible windows observed. Focus acquisition failed, so keyboard interaction was not verified. |
| Performance coverage | Hidden, palette, Settings, 30 s settle, 5-cycle plateau, and 10 s idle CPU / context-switch profile ([perf-profile.md](perf-profile.md)). No controlled keystroke latency or GPU counter trace. | Hidden and forced-visible snapshots. Indexed search requires Everything; end-to-end indexing was not tested. |

The selected Flux launcher tests covered calculator behavior, window geometry, input, result actions, ranking, themes and plugin limits.

Feature rows combine source inspection and documented behavior. A passing unit test does not validate every interactive workflow. Dragging, multi-monitor scaling, IME, accessibility and real plugin execution still need interactive checks. No user settings or installed plugins were changed for the comparison.

The BLaunch measurements use an explicit release build. The default and release builds also had identical executable code sections in the earlier comparison.

## Memory & idle investigation (resolved Dec 30, 2026)

Earlier builds spiked to **166 MiB hidden / 252.8–258 MiB Settings open** private memory and burned **156.3 ms / 10 s** (`1.56%` of one core) in the hidden tray loop. Two fixes resolved both:

1. **Grayscale text atlas (`BLOOD_UI_CLEARTYPE=0` default in `native/os_bridge.c`):** avoided the per-window `2048×2048` ClearType companion atlas, bringing hidden private memory down to **106.4 MiB (112 MB)** and Settings open to **111.3 MiB (117 MB)** (`+4.9 MiB`). After `WM_CLOSE` and 30 s settle (and after 5 open/close cycles + 10 s idle), private memory returned to **106.6 MiB (112 MB)** with handles flat at `578` (no leak).
2. **Adaptive idle wakeups (`src/app.blood` + `blaunch_os_set_wake_hwnd`):** switched the hidden tray loop from `32 ms` (`~31 Hz`) to `250 ms` (`4 Hz`) with instant `PostMessageW(wh, WM_NULL, 0, 0)` wake on hotkey/tray/IPC/async events, reducing 10 s idle CPU from **156.3 ms to 31.3 ms** (`5.0×` lower).

Full measurements and methodology live in [perf-profile.md](perf-profile.md). For deeper per-allocation stack or GPU attribution, capture an elevated WPR trace or inspect the process in Sysinternals VMMap.

## Task Manager name

Windows displays the executable's file description in Task Manager. BLaunch previously set it to “Keyboard-first Windows tray launcher and text expander”. The package metadata now sets it to “BLaunch”. Rebuild and restart BLaunch to see the new name. An already running executable retains the old metadata.

## Sources

- [BLaunch plugin definitions](../src/plugins/p1/p1_dispatch.blood)
- [BLaunch package metadata](../package.blood)
- [Flux v0.1.148 release](https://github.com/m1nuzz/flux-launcher/releases/tag/v0.1.148) and [feature guide](https://github.com/m1nuzz/flux-launcher/blob/v0.1.148/README.md).
