# BLaunch and Flow Launcher

BLaunch 0.3.0 release build and Flow Launcher 2.1.4, Windows x64. Measurements taken 28 December 2026.

**BLaunch ships as one 3.28 MB executable. Flow's installer is 101.79 MB and its installed application is 258.48 MB across 982 files.** Flow bundles .NET 9 and its desktop framework in that installed size.

Windows may display the installer as roughly 97 MB because it uses binary units. The table uses decimal MB throughout.

## Size and memory

| Parameter | BLaunch | Flow Launcher |
| --- | --- | --- |
| Download | 3.28 MB portable executable | 101.79 MB installer or 206.01 MB portable ZIP |
| Installed application | 3.28 MB, 1 file | 258.48 MB, 982 files |
| .NET runtime | None required | .NET 9.0.10 and Windows Desktop 9.0.10 bundled |
| Other runtime dependencies | Imports Microsoft VC++ runtime and Windows libraries | Bundled .NET and app libraries; Windows libraries |
| Working set, running | 164 MB, hidden | 226 MB, window state unknown |
| Private memory, running | 166 MB, hidden | 173 MB, window state unknown |
| Query open, working / private | 169 / 167 MB | Not measured |
| Settings open, working / private | 247 / 258 MB | Not measured |
| Threads, main process | 14, hidden | 22, running |
| Handles, main process | 574, hidden | 2,514, running |

Flow was already running with its existing configuration and unknown uptime. BLaunch used an isolated profile. The comparison is a snapshot, with unequal states. Flow's small executable is a host for the rest of the installation. The .NET runtime is already counted in the folder total. No separate system .NET installation is needed for this self-contained release.

The Task Manager screenshot shows a different moment and memory column. Its figures cannot be compared directly with these working-set and private-memory counters.

## How to read the numbers

All sizes use decimal MB. Installed size counts the application folder and bundled components. Shared Windows components, user settings, caches and separately installed plugins are excluded. Download size and installed size are separate measures.

Memory is from local Windows process counters. Working set is resident memory, including shared pages. Private memory is committed memory owned by the process. Samples cover the main process only and do not measure GPU memory. Results vary with uptime, window state and configuration.

## Feature comparison

| Parameter | BLaunch | Flow Launcher |
| --- | --- | --- |
| Open launcher | Shift+Esc by default | Alt+Space |
| App search | Start Menu and Store apps, fuzzy ranking | App search with plugin priorities |
| File search | Open explicit paths and URLs | Indexed search through Everything or Windows Search |
| Keyboard navigation | Arrows, paging, Tab, Ctrl+K/Ctrl+O actions, F1 preview | Arrows, Tab/Shift+Tab, context menus and F1 preview |
| History and ranking | Recent queries and usage boost | Search history and per-plugin priority |
| Window position | Drag handle, upper/center/remember placement | Configurable launcher size and placement |
| Appearance | Themes, adjustable width and result badges | Themes, preview panel, animation and sound |
| Settings | Integrated library, shortcuts and plugins | Settings and plugin store |
| Text expansion | Global triggers, per-app exclusions and templates | No equivalent documented |
| Game mode | Manual hotkey pause | Game Mode |
| Plugins | Built-in utilities and out-of-process JSON-RPC plugins | Built-in and community plugins, including .NET plugins |
| Automation | CLI and IPC commands | Shell and plugin-manager commands |
| Distribution | Portable executable | Installer and portable ZIP |

## Two plugin examples

| Parameter | BLaunch | Flow Launcher |
| --- | --- | --- |
| Calculator | `= (12 + 8) * 3.5` shows a result card | Calculator evaluates expressions and copies the result |
| Bookmarks | `bm github` searches Chrome, Edge and Brave Default profiles | Browser Bookmarks searches supported browser profiles, including Firefox |

The Flow calculator was covered by release unit tests. Bookmark results were not tested against personal browser data. BLaunch limits bookmark searches to 512 entries and 24 results.

## What was tested

| Check | BLaunch | Flow Launcher |
| --- | --- | --- |
| Automated tests | 105 release tests passed | 287 release tests passed across calculator, search, plugin and storage checks |
| Build and static checks | Blood check, lint and verified build passed | Release test project built with installed .NET SDK 11 and .NET 9 runtime roll-forward |
| Live UI and keyboard | Window placement checked at 96 DPI. Desktop smoke stopped before keyboard checks because it expects the old window class. | Existing installation observed without changing its settings. Interactive query and keyboard checks were unavailable. |
| Performance coverage | Hidden, query and settings snapshots. No controlled keystroke latency, sustained CPU or GPU measurement. | Installed process and folder measured. Startup, query latency and plugin child processes were not measured. |

The Flow test run included calculator, fuzzy matching, query building, program search, URL handling, JSON-RPC plugin responses and temporary JSON storage. The plugin tests used mocks where applicable.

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
- [Flow 2.1.4 release](https://github.com/Flow-Launcher/Flow.Launcher/releases/tag/v2.1.4) and [feature guide](https://github.com/Flow-Launcher/Flow.Launcher/blob/v2.1.4/README.md).
