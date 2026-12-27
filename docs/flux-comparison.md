# BLaunch and Flux Launcher

BLaunch 0.3.0 release build and Flux Launcher v0.1.148, Windows x64. Measurements taken 28 December 2026.

**BLaunch is 3.28 MB and Flux portable is 3.34 MB.** Both are single application executables. Flux's installer download is 3.88 MB. Both use shared Windows and Microsoft VC++ runtime libraries.

## Size and memory

| Parameter | BLaunch | Flux Launcher |
| --- | --- | --- |
| Download | 3.28 MB portable executable | 3.34 MB portable executable or 3.88 MB installer |
| Portable application | 3.28 MB, 1 file | 3.34 MB, 1 file |
| .NET runtime | None required | None required |
| Other runtime dependencies | Imports Microsoft VC++ runtime and Windows libraries | Requires Microsoft VC++ 2015–2022 x64 and Windows libraries |
| Hidden working set | 164 MB | 39 MB |
| Hidden private memory | 166 MB | 15 MB |
| Visible working / private | 169 / 167 MB, query open | 58 / 28 MB, window forced visible |
| Settings working / private | 247 / 258 MB | Not measured |
| Threads, hidden | 14 | 23 |
| Handles, hidden | 574 | 404 |

The portable sizes exclude shared runtime libraries. Flux's visible window was forced open for measurement, so its query state is unknown. BLaunch's release build retained high private memory. A minimal Blood UI window used about 118–122 MB private, compared with under 1 MB for a minimal non-UI Blood program. This points to the UI host and its dependencies as a major contributor. Allocation ownership and GPU usage remain unmeasured.

## How to read the numbers

All sizes use decimal MB. Installed size counts the application folder and bundled components. Shared Windows components, user settings, caches and separately installed plugins are excluded. Download size and installed size are separate measures.

Memory is from local Windows process counters. Working set is resident memory, including shared pages. Private memory is committed memory owned by the process. Samples cover the main process only and do not measure GPU memory. Results vary with uptime, window state and configuration.

## Feature comparison

| Parameter | BLaunch | Flux Launcher |
| --- | --- | --- |
| Open launcher | Shift+Esc by default | Alt+Space by default |
| App search | Start Menu and Store apps, fuzzy ranking | App-first search with deduplication |
| File search | Open explicit paths and URLs | Everything IPC for indexed files and folders |
| Keyboard navigation | Arrows, paging, Tab, Ctrl+K/Ctrl+O actions, F1 preview | Arrows, Tab, action mode, history and copy path |
| History and ranking | Recent queries and usage boost | Selectable history, pins and app/file ranking |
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
| Automated tests | 105 release tests passed | 77 core and SDK tests passed, 1 ignored. 95 selected launcher tests passed. |
| Build and static checks | Blood check, lint and verified build passed | Pinned Rust source tested; portable release hash verified |
| Live UI and keyboard | Window placement checked at 96 DPI. Desktop smoke stopped before keyboard checks because it expects the old window class. | Hidden and forced-visible windows observed. Focus acquisition failed, so keyboard interaction was not verified. |
| Performance coverage | Hidden, query and settings snapshots. No controlled keystroke latency, sustained CPU or GPU measurement. | Hidden and forced-visible snapshots. Indexed search requires Everything; end-to-end indexing was not tested. |

The selected Flux launcher tests covered calculator behavior, window geometry, input, result actions, ranking, themes and plugin limits.

Feature rows combine source inspection and documented behavior. A passing unit test does not validate every interactive workflow. Dragging, multi-monitor scaling, IME, accessibility and real plugin execution still need interactive checks. No user settings or installed plugins were changed for the comparison.

The BLaunch measurements use an explicit release build. The default and release builds also had identical executable code sections in the earlier comparison.

## Memory investigation · WIP

The likely source of the jump is the Windows `pkg/ui` host and its D3D12 resources. A minimal Blood program without a window used about 0.7 MB private. A bare 320 × 200 UI window used about 118–122 MB private. BLaunch reached about 166 MB hidden and 258 MB with Settings open. The roughly 92 MB increase with the second window suggests per-window graphics or host allocations.

The palette stays alive when hidden via `close: .Hide` in [app.blood](../src/app.blood). The Settings window uses a separate window declaration. Allocation-region sizes suggest where to look, but they do not identify the allocator or prove D3D12 device duplication.

A lightweight Win32/C GUI was reported at around 3–5 MB. That figure lacks a matched measurement here and is a reference point only. BLaunch remains Blood-first.

The open question is whether removing the hidden palette window from the Blood UI runner releases its resources. Measure private memory before opening Settings, while open, and after closing it. Compare popup latency and memory if the palette is recreated on demand. Allocation stacks or GPU profiling would help identify the remaining cost.

## Task Manager name

Windows displays the executable's file description in Task Manager. BLaunch previously set it to “Keyboard-first Windows tray launcher and text expander”. The package metadata now sets it to “BLaunch”. Rebuild and restart BLaunch to see the new name. An already running executable retains the old metadata.

## Sources

- [BLaunch plugin definitions](../src/plugins/p1/p1_dispatch.blood)
- [BLaunch package metadata](../package.blood)
- [Flux v0.1.148 release](https://github.com/m1nuzz/flux-launcher/releases/tag/v0.1.148) and [feature guide](https://github.com/m1nuzz/flux-launcher/blob/v0.1.148/README.md).
